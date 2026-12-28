// Smallest Vulkan needed to run a compute shader on guest memory.
#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <vector>

struct Buffer {
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  void* data = nullptr;
  VkDeviceSize size = 0;
};

class Gpu {
 public:
  bool Start();
  ~Gpu();
  // CPU-visible memory the GPU can read and write.
  Buffer Allocate(VkDeviceSize size, VkBufferUsageFlags usage);
  void Free(Buffer& buffer);
  // Runs the shader once per group. Bindings as in the converter's test shaders; null buffers are left out.
  bool Run(const std::vector<uint32_t>& spirv, uint32_t groups, const Buffer& guest, const Buffer& parameters,
           uint32_t parameter_binding, const Buffer& in, const Buffer& out);

 private:
  VkInstance instance_ = VK_NULL_HANDLE;
  VkPhysicalDevice physical_ = VK_NULL_HANDLE;
  VkDevice device_ = VK_NULL_HANDLE;
  VkQueue queue_ = VK_NULL_HANDLE;
  VkCommandPool pool_ = VK_NULL_HANDLE;
};
