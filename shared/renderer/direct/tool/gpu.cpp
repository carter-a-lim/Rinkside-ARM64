#include "gpu.h"

#include <cstdio>

bool Gpu::Start() {
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo instance{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  instance.pApplicationInfo = &app;
  if (vkCreateInstance(&instance, nullptr, &instance_) != VK_SUCCESS) return false;
  uint32_t count = 0;
  vkEnumeratePhysicalDevices(instance_, &count, nullptr);
  std::vector<VkPhysicalDevice> devices(count);
  vkEnumeratePhysicalDevices(instance_, &count, devices.data());
  VkPhysicalDeviceProperties properties{};
  for (VkPhysicalDevice device : devices) {
    vkGetPhysicalDeviceProperties(device, &properties);
    if (!physical_ || properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) physical_ = device;
  }
  if (!physical_) return false;
  vkGetPhysicalDeviceProperties(physical_, &properties);
  std::printf("running on %s\n", properties.deviceName);
  // Queue family 0 has compute on every desktop driver.
  const float priority = 1;
  VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  queue.queueCount = 1;
  queue.pQueuePriorities = &priority;
  VkDeviceCreateInfo device{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  device.queueCreateInfoCount = 1;
  device.pQueueCreateInfos = &queue;
  if (vkCreateDevice(physical_, &device, nullptr, &device_) != VK_SUCCESS) return false;
  vkGetDeviceQueue(device_, 0, 0, &queue_);
  VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  return vkCreateCommandPool(device_, &pool, nullptr, &pool_) == VK_SUCCESS;
}

Gpu::~Gpu() {
  if (device_) {
    vkDestroyCommandPool(device_, pool_, nullptr);
    vkDestroyDevice(device_, nullptr);
  }
  if (instance_) vkDestroyInstance(instance_, nullptr);
}

Buffer Gpu::Allocate(VkDeviceSize size, VkBufferUsageFlags usage) {
  Buffer b;
  b.size = size;
  VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  info.size = size;
  info.usage = usage;
  if (vkCreateBuffer(device_, &info, nullptr, &b.buffer) != VK_SUCCESS) return {};
  VkMemoryRequirements needs;
  vkGetBufferMemoryRequirements(device_, b.buffer, &needs);
  VkPhysicalDeviceMemoryProperties types;
  vkGetPhysicalDeviceMemoryProperties(physical_, &types);
  const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                     VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
  for (uint32_t i = 0; i < types.memoryTypeCount; ++i) {
    if (!(needs.memoryTypeBits >> i & 1) || (types.memoryTypes[i].propertyFlags & want) != want) continue;
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = needs.size;
    allocate.memoryTypeIndex = i;
    if (vkAllocateMemory(device_, &allocate, nullptr, &b.memory) != VK_SUCCESS) continue;
    vkBindBufferMemory(device_, b.buffer, b.memory, 0);
    vkMapMemory(device_, b.memory, 0, VK_WHOLE_SIZE, 0, &b.data);
    return b;
  }
  vkDestroyBuffer(device_, b.buffer, nullptr);
  return {};
}

void Gpu::Free(Buffer& b) {
  vkDestroyBuffer(device_, b.buffer, nullptr);
  vkFreeMemory(device_, b.memory, nullptr);
  b = {};
}

bool Gpu::Run(const std::vector<uint32_t>& spirv, uint32_t groups, const Buffer& guest, const Buffer& parameters,
              uint32_t parameter_binding, const Buffer& in, const Buffer& out) {
  struct Slot { uint32_t binding; VkDescriptorType type; const Buffer* buffer; };
  std::vector<Slot> slots = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &guest},
                             {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &in},
                             {5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &out},
                             {parameter_binding, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &parameters}};
  std::vector<VkDescriptorSetLayoutBinding> bindings;
  for (const Slot& slot : slots) bindings.push_back({slot.binding, slot.type, slot.binding == 0 ? 4u : 1u, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
  VkDescriptorSetLayoutCreateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  set_info.bindingCount = uint32_t(bindings.size());
  set_info.pBindings = bindings.data();
  VkDescriptorSetLayout set_layout;
  vkCreateDescriptorSetLayout(device_, &set_info, nullptr, &set_layout);
  VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  layout_info.setLayoutCount = 1;
  layout_info.pSetLayouts = &set_layout;
  VkPipelineLayout layout;
  vkCreatePipelineLayout(device_, &layout_info, nullptr, &layout);
  VkShaderModuleCreateInfo module_info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  module_info.codeSize = spirv.size() * 4;
  module_info.pCode = spirv.data();
  VkShaderModule module;
  vkCreateShaderModule(device_, &module_info, nullptr, &module);
  VkComputePipelineCreateInfo pipeline_info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
  pipeline_info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "main", nullptr};
  pipeline_info.layout = layout;
  VkPipeline pipeline = VK_NULL_HANDLE;
  const bool made = vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipeline_info, nullptr, &pipeline) == VK_SUCCESS;

  const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1}};
  VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  pool_info.maxSets = 1;
  pool_info.poolSizeCount = 2;
  pool_info.pPoolSizes = sizes;
  VkDescriptorPool descriptors;
  vkCreateDescriptorPool(device_, &pool_info, nullptr, &descriptors);
  VkDescriptorSetAllocateInfo set_allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  set_allocate.descriptorPool = descriptors;
  set_allocate.descriptorSetCount = 1;
  set_allocate.pSetLayouts = &set_layout;
  VkDescriptorSet set;
  vkAllocateDescriptorSets(device_, &set_allocate, &set);
  for (const Slot& slot : slots) {
    VkDescriptorBufferInfo buffers[4];
    const uint32_t count = slot.binding == 0 ? 4 : 1;
    for (uint32_t i = 0; i < count; ++i)
      buffers[i] = {slot.buffer->buffer, VkDeviceSize(i) * (slot.buffer->size / 4), slot.buffer->size / 4};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.dstBinding = slot.binding;
    write.descriptorCount = count;
    write.descriptorType = slot.type;
    write.pBufferInfo = buffers;
    vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
  }

  bool ok = made;
  if (made) {
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = pool_;
    allocate.commandBufferCount = 1;
    VkCommandBuffer commands;
    vkAllocateCommandBuffers(device_, &allocate, &commands);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vkBeginCommandBuffer(commands, &begin);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
    vkCmdDispatch(commands, groups, 1, 1);
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
    vkEndCommandBuffer(commands);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &commands;
    ok = vkQueueSubmit(queue_, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS && vkQueueWaitIdle(queue_) == VK_SUCCESS;
    vkFreeCommandBuffers(device_, pool_, 1, &commands);
  }
  vkDestroyDescriptorPool(device_, descriptors, nullptr);
  if (pipeline) vkDestroyPipeline(device_, pipeline, nullptr);
  vkDestroyShaderModule(device_, module, nullptr);
  vkDestroyPipelineLayout(device_, layout, nullptr);
  vkDestroyDescriptorSetLayout(device_, set_layout, nullptr);
  return ok;
}
