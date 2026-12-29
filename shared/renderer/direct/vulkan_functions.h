// The Vulkan functions the renderer calls, taken from the driver directly instead of through the loader library.
// Only for the renderer's own files: inside nhl::direct these names hide the library's.
#pragma once

#include <vulkan/vulkan.h>

#define NHL_DIRECT_INSTANCE_FUNCTIONS(X) \
  X(vkGetDeviceProcAddr) X(vkGetPhysicalDeviceFormatProperties) X(vkGetPhysicalDeviceMemoryProperties) \
  X(vkGetPhysicalDeviceProperties)

#define NHL_DIRECT_DEVICE_FUNCTIONS(X) \
  X(vkAllocateCommandBuffers) X(vkAllocateDescriptorSets) X(vkAllocateMemory) X(vkBeginCommandBuffer) \
  X(vkBindBufferMemory) X(vkBindImageMemory) X(vkCmdBeginRendering) X(vkCmdClearColorImage) X(vkCmdBlitImage) X(vkCmdBindDescriptorSets) \
  X(vkCmdBindIndexBuffer) X(vkCmdBindPipeline) X(vkCmdClearAttachments) X(vkCmdCopyBuffer) \
  X(vkCmdCopyBufferToImage) X(vkCmdCopyImage) X(vkCmdCopyImageToBuffer) X(vkCmdDraw) X(vkCmdDrawIndexed) \
  X(vkCmdFillBuffer) \
  X(vkCmdEndRendering) X(vkCmdPipelineBarrier) X(vkCmdPushConstants) X(vkCmdResetQueryPool) X(vkCmdResolveImage) \
  X(vkCmdSetBlendConstants) X(vkCmdSetCullMode) X(vkCmdSetDepthBias) X(vkCmdSetDepthBiasEnable) \
  X(vkCmdSetDepthCompareOp) X(vkCmdSetDepthTestEnable) X(vkCmdSetDepthWriteEnable) X(vkCmdSetFrontFace) \
  X(vkCmdSetPrimitiveRestartEnable) X(vkCmdSetPrimitiveTopology) X(vkCmdSetScissor) \
  X(vkCmdSetStencilCompareMask) X(vkCmdSetStencilOp) X(vkCmdSetStencilReference) X(vkCmdSetStencilTestEnable) \
  X(vkCmdSetStencilWriteMask) X(vkCmdSetViewport) X(vkCmdWriteTimestamp) X(vkCreateBuffer) \
  X(vkCreateCommandPool) X(vkCreateDescriptorPool) X(vkCreateDescriptorSetLayout) X(vkCreateFence) \
  X(vkCreateGraphicsPipelines) X(vkCreateImage) X(vkCreateImageView) X(vkCreatePipelineCache) \
  X(vkCreatePipelineLayout) X(vkCreateQueryPool) X(vkCreateSampler) X(vkCreateShaderModule) X(vkDestroyBuffer) \
  X(vkDestroyCommandPool) X(vkDestroyDescriptorPool) X(vkDestroyDescriptorSetLayout) X(vkDestroyFence) \
  X(vkDestroyImage) X(vkDestroyImageView) X(vkDestroyPipeline) X(vkDestroyPipelineCache) \
  X(vkDestroyPipelineLayout) X(vkDestroyQueryPool) X(vkDestroySampler) X(vkDestroyShaderModule) \
  X(vkEndCommandBuffer) X(vkFreeMemory) X(vkGetBufferMemoryRequirements) X(vkGetFenceStatus) X(vkGetImageMemoryRequirements) \
  X(vkGetPipelineCacheData) X(vkGetQueryPoolResults) X(vkMapMemory) X(vkQueueSubmit) X(vkResetCommandPool) \
  X(vkResetDescriptorPool) X(vkResetFences) X(vkUpdateDescriptorSets) X(vkWaitForFences)

namespace nhl::direct {

#define X(name) inline PFN_##name name = nullptr;
NHL_DIRECT_INSTANCE_FUNCTIONS(X)
NHL_DIRECT_DEVICE_FUNCTIONS(X)
#undef X

// False if the driver lacks one of them.
inline bool LoadVulkanFunctions(PFN_vkGetInstanceProcAddr get, VkInstance instance, VkDevice device) {
  bool ok = true;
#define X(name) ok &= (name = reinterpret_cast<PFN_##name>(get(instance, #name))) != nullptr;
  NHL_DIRECT_INSTANCE_FUNCTIONS(X)
#undef X
  if (!ok) return false;
#define X(name) ok &= (name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name))) != nullptr;
  NHL_DIRECT_DEVICE_FUNCTIONS(X)
#undef X
  return ok;
}

}  // namespace nhl::direct
