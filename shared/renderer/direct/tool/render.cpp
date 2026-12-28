// render <recording> <picture> [repeats] [shader folder] [no-validation]: draws the recording and saves the last frame.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "../renderer.h"
#include "../shader_store.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

#include "compile.h"
#include "png.h"
#include "recording.h"

using namespace nhl::direct;

namespace {

std::map<std::string, uint32_t> g_messages;

VKAPI_ATTR VkBool32 VKAPI_CALL OnMessage(VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
                                         const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
  if (g_messages.size() < 40) ++g_messages[std::string(data->pMessage).substr(0, 700)];
  return VK_FALSE;
}

struct Device {
  VkInstance instance = VK_NULL_HANDLE;
  RendererDevice renderer{};
  VkQueue queue = VK_NULL_HANDLE;
  std::vector<double> submit_ms;  // How long the driver took to accept each submission.

  bool Start(bool validation) {
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    const char* layer = "VK_LAYER_KHRONOS_validation";
    const char* debug = "VK_EXT_debug_utils";
    VkDebugUtilsMessengerCreateInfoEXT messenger{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    messenger.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
    messenger.pfnUserCallback = OnMessage;
    if (validation) {
      info.enabledLayerCount = info.enabledExtensionCount = 1;
      info.ppEnabledLayerNames = &layer;
      info.ppEnabledExtensionNames = &debug;
      info.pNext = &messenger;
    }
    if (vkCreateInstance(&info, nullptr, &instance) != VK_SUCCESS) return false;
    if (validation) {
      VkDebugUtilsMessengerEXT handle;
      reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"))(instance, &messenger, nullptr, &handle);
    }
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance, &count, devices.data());
    for (VkPhysicalDevice device : devices) {
      VkPhysicalDeviceProperties properties;
      vkGetPhysicalDeviceProperties(device, &properties);
      if (!renderer.physical || properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) renderer.physical = device;
    }
    if (!renderer.physical) return false;
    VkPhysicalDeviceVulkan13Features v13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    v13.dynamicRendering = v13.shaderDemoteToHelperInvocation = VK_TRUE;
    VkPhysicalDeviceVulkan12Features v12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &v13};
    v12.runtimeDescriptorArray = v12.descriptorBindingPartiallyBound = v12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
    v12.descriptorBindingUpdateUnusedWhilePending = v12.samplerMirrorClampToEdge = VK_TRUE;
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &v12};
    features.features.samplerAnisotropy = features.features.textureCompressionBC = VK_TRUE;
    features.features.shaderSampledImageArrayDynamicIndexing = VK_TRUE;
    const float priority = 1;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo create{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &features};
    create.queueCreateInfoCount = 1;
    create.pQueueCreateInfos = &queue_info;
    if (vkCreateDevice(renderer.physical, &create, nullptr, &renderer.device) != VK_SUCCESS) return false;
    vkGetDeviceQueue(renderer.device, 0, 0, &queue);
    renderer.functions = vkGetInstanceProcAddr;
    renderer.no_fast_memory = std::getenv("DIRECT_TOOL_NO_FAST_MEMORY") != nullptr;
    renderer.instance = instance;
    renderer.submit = [this](const VkSubmitInfo& info, VkFence fence) {
      const auto from = std::chrono::steady_clock::now();
      const VkResult result = vkQueueSubmit(queue, 1, &info, fence);
      submit_ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count());
      return result;
    };
    return true;
  }
  ~Device() {
    if (renderer.device) vkDestroyDevice(renderer.device, nullptr);
  }
};

// DIRECT_TOOL_SCALE=<halves>: 2 is 720p (default), 3 is 1080p, 4 is 1440p, 6 is 4K.
void SetScale(Renderer& renderer) {
  if (const char* scale = std::getenv("DIRECT_TOOL_SCALE")) renderer.settings.scale_halves = uint32_t(std::clamp(std::atoi(scale), 2, 8));
}

std::vector<uint32_t> CompileStage(const std::string& glsl, bool pixel, std::string& error) {
  return CompileGlsl(glsl, pixel ? GlslStage::kPixel : GlslStage::kVertex, error);
}

// Saves what is on screen at every swap. Can leave out all draws from a given one on, to look at a frame half way.
struct Watch : CommandReader::Sink {
  Renderer& renderer;
  uint32_t left;
  std::vector<uint32_t> picture;
  uint32_t width = 0, height = 0;
  bool ok = false;
  Watch(Renderer& to, uint32_t count) : renderer(to), left(count) {}
  void Draw(const CommandReader& state, const DrawCommand& draw) override {
    // DIRECT_TOOL_SKIP=<pixel shader hash> leaves out its draws, to find what draws a thing.
    static const char* skip = std::getenv("DIRECT_TOOL_SKIP");
    const ShaderCode* pixel = skip ? state.shader(ShaderStage::kPixel) : nullptr;
    if (pixel && pixel->hash == std::strtoull(skip, nullptr, 16)) return;
    if (left && left--) renderer.Draw(state, draw);
  }
  void Swap(uint32_t address, uint32_t w, uint32_t h) override {
    renderer.Swap(address, w, h);
    ok = renderer.ReadPicture(picture, width, height);
  }
};

}  // namespace

int Render(int argc, char** argv) {
  const int repeats = argc > 2 ? std::atoi(argv[2]) : 1;
  const std::string folder = argc > 3 ? argv[3] : "shaders";
  const bool validation = argc <= 4 || std::strcmp(argv[4], "no-validation");
  const ShaderStore store(folder, CompileStage);
  Trace trace;
  if (!trace.Load(argv[0])) return std::printf("FAIL %s\n", trace.error().c_str()), 1;
  Device device;
  if (!device.Start(validation)) return std::printf("FAIL no Vulkan 1.3 device\n"), 1;
  bool ok = true;
  std::vector<double> times;
  {
    Renderer renderer(device.renderer, [&](const std::string& glsl, bool pixel, std::string& error) { return store.Get(glsl, pixel, error); });
    SetScale(renderer);
    // For debugging: DIRECT_TOOL_STOP=<draws> stops early, DIRECT_TOOL_COPIES saves every picture copied out as well.
    const char* stop = std::getenv("DIRECT_TOOL_STOP");
    renderer.settings.soft_shadows = std::getenv("DIRECT_TOOL_SOFT_SHADOWS") != nullptr;
    renderer.settings.time_passes = std::getenv("DIRECT_TOOL_TIMES") != nullptr;
    Recording recording;
    recording.written = [&](uint32_t address, uint32_t size) { renderer.MemoryWritten(address, size); };
    for (int i = 0; ok && i < repeats; ++i) {
      const uint64_t frames = renderer.counts().frames;
      const auto start = std::chrono::steady_clock::now();
      ok = recording.Play(trace, &renderer) && renderer.ok();
      times.push_back(std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() * 1000 / double(std::max<uint64_t>(renderer.counts().frames - frames, 1)));
    }
    const Renderer::Counts c = renderer.counts();
    // Once more for the picture. The last frame of a recording is often drawn but not shown.
    Watch watch(renderer, stop ? uint32_t(std::atoi(stop)) : ~0u);
    ok = ok && recording.Play(trace, &watch);
    if (watch.ok) WritePng(argv[1], watch.width, watch.height, watch.picture);
    else std::printf("FAIL no picture\n"), ok = false;
    std::vector<uint32_t> picture;
    uint32_t width = 0, height = 0;
    if (std::getenv("DIRECT_TOOL_COPIES"))
      for (uint32_t address : renderer.CopiedAddresses()) {
        char name[32];
        std::snprintf(name, sizeof(name), ".%08X.png", address);
        if (renderer.ReadPicture(picture, width, height, address)) {
          for (uint32_t& pixel : picture) pixel |= 0xFF000000;
          WritePng(argv[1] + std::string(name), width, height, picture);
        }
      }
    for (auto& [text, count] : renderer.problems()) {
      const bool note = !text.compare(0, 5, "note:");
      std::printf("%s %s (%u times)\n", note ? "    " : "FAIL", text.c_str(), count);
      ok &= note;
    }
    for (auto& [what, time] : renderer.pass_seconds())
      std::printf("GPU %7.3f ms per run, %3.0f times: %s\n", time.first * 1000 / (repeats + 1), double(time.second) / (repeats + 1), what.c_str());
    std::printf("per frame: %.0f draws, %.0f skipped, %.0f passes, %.0f copies, %.1f MB parameters, %.2f MB uploads. In all %llu pipelines, "
                "%llu texture uploads, %llu index conversions\n", double(c.draws) / c.frames, double(c.skipped) / c.frames, double(c.passes) / c.frames,
                double(c.copies) / c.frames, c.parameter_bytes / 1e6 / c.frames, c.upload_bytes / 1e6 / c.frames, (unsigned long long)c.pipelines,
                (unsigned long long)c.texture_uploads, (unsigned long long)c.index_conversions);
  }
  for (auto& [text, count] : g_messages) std::printf("FAIL validation, %u times: %s\n", count, text.c_str());
  ok &= g_messages.empty();
  std::sort(times.begin(), times.end());
  std::printf("%s %.3f ms per frame with the reading of the recording (middle of %zu runs)\n", ok ? "PASS" : "FAIL", times.empty() ? 0.0 : times[times.size() / 2], times.size());
  return ok ? 0 : 1;
}

// bench <recording> <shader folder> <seconds> [read]: processor and GPU time per frame. "read" only reads the recording,
// to take that cost out. The numbers are made like those of NHL_REPLAY_BENCH in the game.
int Bench(int argc, char** argv) {
  if (argc < 3) return std::printf("bench <recording> <shader folder> <seconds> [read]\n"), 1;
  Trace trace;
  if (!trace.Load(argv[0])) return std::printf("FAIL %s\n", trace.error().c_str()), 1;
  Device device;
  if (!device.Start(false)) return std::printf("FAIL no Vulkan 1.3 device\n"), 1;
  const ShaderStore store(argv[1], CompileStage);
  const double seconds = std::atof(argv[2]);
  const bool read_only = argc > 3;
  trace.benchmark = true;
  Renderer renderer(device.renderer, [&](const std::string& glsl, bool pixel, std::string& error) { return store.Get(glsl, pixel, error); });
  SetScale(renderer);
  Recording recording;
  uint64_t swaps = 0;
  auto play = [&] {
    if (!read_only) return recording.Play(trace, &renderer);
    TraceHandler handler;
    handler.packet = [](const uint32_t*, uint32_t) { return true; };
    handler.registers = [](uint32_t, const uint32_t*, uint32_t) {};
    handler.swap = [&] { ++swaps; };
    return trace.Play(recording.memory, handler);
  };
  if (!read_only) recording.written = [&](uint32_t address, uint32_t size) { renderer.MemoryWritten(address, size); };
  auto read = [](double& thread, double& process) {
    FILETIME created, ended, kernel, user;
    auto sum = [&] { return double((uint64_t(kernel.dwHighDateTime) << 32 | kernel.dwLowDateTime) + (uint64_t(user.dwHighDateTime) << 32 | user.dwLowDateTime)) / 1e4; };
    GetThreadTimes(GetCurrentThread(), &created, &ended, &kernel, &user), thread = sum();
    GetProcessTimes(GetCurrentProcess(), &created, &ended, &kernel, &user), process = sum();
  };
  for (int i = 0; i < 10; ++i)
    if (!play()) return 1;
  double thread = 0, process = 0, thread_end = 0, process_end = 0;
  const uint64_t first = read_only ? swaps : renderer.counts().frames;
  read(thread, process);
  trace.packet_seconds = 0;
  const double waited = renderer.counts().waited;
  const auto start = std::chrono::steady_clock::now();
  auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
  int plays = 0;
  for (; elapsed() < seconds; ++plays)
    if (!play()) return 1;
  read(thread_end, process_end);
  // Per run of the whole recording: swaps are not a fair unit, since programs count a leading or trailing one differently.
  const double wall = elapsed(), n = std::max(plays, 1), frames = double((read_only ? swaps : renderer.counts().frames) - first) / n;
  std::printf("per run ms: packets=%.3f thread cpu=%.3f process cpu=%.3f wall=%.3f gpu wait=%.3f (%d runs, %.2f swaps per run)\n",
              (trace.packet_seconds - (renderer.counts().waited - waited)) * 1000 / n, (thread_end - thread) / n,
              (process_end - process) / n, wall * 1000 / n, (renderer.counts().waited - waited) * 1000 / n, plays, frames);
  if (std::vector<double>& ms = device.submit_ms; !ms.empty()) {
    std::sort(ms.begin(), ms.end());
    std::printf("submit ms: middle=%.3f 90%%=%.3f 99%%=%.3f longest=%.3f, over 0.8 ms: %.1f%% of %zu\n", ms[ms.size() / 2],
                ms[ms.size() * 9 / 10], ms[ms.size() * 99 / 100], ms.back(),
                100.0 * double(ms.end() - std::upper_bound(ms.begin(), ms.end(), 0.8)) / double(ms.size()), ms.size());
  }
  return 0;
}
