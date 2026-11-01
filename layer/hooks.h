#pragma once

#include <vulkan/vulkan.h>

#define PPT_EXPORT extern "C" __attribute__((visibility("default")))

PPT_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char* name);

namespace ppt {

VKAPI_ATTR VkResult VKAPI_CALL allocateCommandBuffers(VkDevice device,
        const VkCommandBufferAllocateInfo* info, VkCommandBuffer* buffers);
VKAPI_ATTR void VKAPI_CALL freeCommandBuffers(VkDevice device, VkCommandPool pool,
        uint32_t count, const VkCommandBuffer* buffers);
VKAPI_ATTR void VKAPI_CALL destroyCommandPool(VkDevice device, VkCommandPool pool,
        const VkAllocationCallbacks* allocator);
VKAPI_ATTR VkResult VKAPI_CALL beginCommandBuffer(VkCommandBuffer buffer,
        const VkCommandBufferBeginInfo* info);
VKAPI_ATTR VkResult VKAPI_CALL resetCommandBuffer(VkCommandBuffer buffer, VkCommandBufferResetFlags flags);
VKAPI_ATTR VkResult VKAPI_CALL resetCommandPool(VkDevice handle, VkCommandPool pool,
        VkCommandPoolResetFlags flags);
VKAPI_ATTR void VKAPI_CALL cmdDraw(VkCommandBuffer buffer, uint32_t vertices, uint32_t instanceCount,
        uint32_t firstVertex, uint32_t firstInstance);
VKAPI_ATTR void VKAPI_CALL cmdDrawIndexed(VkCommandBuffer buffer, uint32_t indices, uint32_t instanceCount,
        uint32_t firstIndex, int32_t vertexOffset, uint32_t firstInstance);
VKAPI_ATTR void VKAPI_CALL cmdDrawIndirect(VkCommandBuffer buffer, VkBuffer args, VkDeviceSize offset,
        uint32_t drawCount, uint32_t stride);
VKAPI_ATTR void VKAPI_CALL cmdDrawIndexedIndirect(VkCommandBuffer buffer, VkBuffer args, VkDeviceSize offset,
        uint32_t drawCount, uint32_t stride);
VKAPI_ATTR VkResult VKAPI_CALL createBuffer(VkDevice handle, const VkBufferCreateInfo* info,
        const VkAllocationCallbacks* allocator, VkBuffer* buffer);
VKAPI_ATTR void VKAPI_CALL destroyBuffer(VkDevice handle, VkBuffer buffer, const VkAllocationCallbacks* allocator);
VKAPI_ATTR VkResult VKAPI_CALL createGraphicsPipelines(VkDevice handle, VkPipelineCache cache,
        uint32_t count, const VkGraphicsPipelineCreateInfo* infos, const VkAllocationCallbacks* allocator,
        VkPipeline* pipelines);
VKAPI_ATTR void VKAPI_CALL destroyPipeline(VkDevice handle, VkPipeline pipeline, const VkAllocationCallbacks* allocator);
VKAPI_ATTR void VKAPI_CALL cmdBindPipeline(VkCommandBuffer buffer, VkPipelineBindPoint point, VkPipeline pipeline);
VKAPI_ATTR void VKAPI_CALL cmdSetPrimitiveTopology(VkCommandBuffer buffer, VkPrimitiveTopology topology);
VKAPI_ATTR void VKAPI_CALL cmdSetPrimitiveTopologyEXT(VkCommandBuffer buffer, VkPrimitiveTopology topology);
VKAPI_ATTR void VKAPI_CALL cmdBindShadersEXT(VkCommandBuffer buffer, uint32_t count,
        const VkShaderStageFlagBits* stages, const VkShaderEXT* shaders);
VKAPI_ATTR void VKAPI_CALL cmdBindIndexBuffer(VkCommandBuffer buffer, VkBuffer indexBuffer, VkDeviceSize offset,
        VkIndexType indexType);
VKAPI_ATTR void VKAPI_CALL cmdBindIndexBuffer2(VkCommandBuffer buffer, VkBuffer indexBuffer, VkDeviceSize offset,
        VkDeviceSize size, VkIndexType indexType);
VKAPI_ATTR void VKAPI_CALL cmdBindIndexBuffer2KHR(VkCommandBuffer buffer, VkBuffer indexBuffer, VkDeviceSize offset,
        VkDeviceSize size, VkIndexType indexType);
VKAPI_ATTR VkResult VKAPI_CALL queueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo* submits, VkFence fence);
VKAPI_ATTR VkResult VKAPI_CALL queueSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2* submits, VkFence fence);
VKAPI_ATTR VkResult VKAPI_CALL queueSubmit2KHR(VkQueue queue, uint32_t count, const VkSubmitInfo2* submits, VkFence fence);
VKAPI_ATTR VkResult VKAPI_CALL queuePresentKHR(VkQueue queue, const VkPresentInfoKHR* info);
VKAPI_ATTR VkResult VKAPI_CALL createRenderPass(VkDevice handle, const VkRenderPassCreateInfo* info,
        const VkAllocationCallbacks* allocator, VkRenderPass* renderPass);
VKAPI_ATTR VkResult VKAPI_CALL createRenderPass2(VkDevice handle, const VkRenderPassCreateInfo2* info,
        const VkAllocationCallbacks* allocator, VkRenderPass* renderPass);
VKAPI_ATTR VkResult VKAPI_CALL createRenderPass2KHR(VkDevice handle, const VkRenderPassCreateInfo2* info,
        const VkAllocationCallbacks* allocator, VkRenderPass* renderPass);
VKAPI_ATTR void VKAPI_CALL destroyRenderPass(VkDevice handle, VkRenderPass renderPass,
        const VkAllocationCallbacks* allocator);
VKAPI_ATTR void VKAPI_CALL cmdBeginRenderPass(VkCommandBuffer buffer, const VkRenderPassBeginInfo* info,
        VkSubpassContents contents);
VKAPI_ATTR void VKAPI_CALL cmdBeginRenderPass2(VkCommandBuffer buffer, const VkRenderPassBeginInfo* info,
        const VkSubpassBeginInfo* subpassBegin);
VKAPI_ATTR void VKAPI_CALL cmdBeginRenderPass2KHR(VkCommandBuffer buffer, const VkRenderPassBeginInfo* info,
        const VkSubpassBeginInfo* subpassBegin);
VKAPI_ATTR void VKAPI_CALL cmdNextSubpass(VkCommandBuffer buffer, VkSubpassContents contents);
VKAPI_ATTR void VKAPI_CALL cmdNextSubpass2(VkCommandBuffer buffer, const VkSubpassBeginInfo* subpassBegin,
        const VkSubpassEndInfo* subpassEnd);
VKAPI_ATTR void VKAPI_CALL cmdNextSubpass2KHR(VkCommandBuffer buffer, const VkSubpassBeginInfo* subpassBegin,
        const VkSubpassEndInfo* subpassEnd);
VKAPI_ATTR void VKAPI_CALL cmdEndRenderPass(VkCommandBuffer buffer);
VKAPI_ATTR void VKAPI_CALL cmdEndRenderPass2(VkCommandBuffer buffer, const VkSubpassEndInfo* subpassEnd);
VKAPI_ATTR void VKAPI_CALL cmdEndRenderPass2KHR(VkCommandBuffer buffer, const VkSubpassEndInfo* subpassEnd);
VKAPI_ATTR VkResult VKAPI_CALL createCommandPool(VkDevice handle, const VkCommandPoolCreateInfo* info,
        const VkAllocationCallbacks* allocator, VkCommandPool* pool);
VKAPI_ATTR VkResult VKAPI_CALL createQueryPool(VkDevice handle, const VkQueryPoolCreateInfo* info,
        const VkAllocationCallbacks* allocator, VkQueryPool* pool);
VKAPI_ATTR void VKAPI_CALL destroyQueryPool(VkDevice handle, VkQueryPool pool, const VkAllocationCallbacks* allocator);
VKAPI_ATTR void VKAPI_CALL cmdBeginQuery(VkCommandBuffer buffer, VkQueryPool pool, uint32_t query, VkQueryControlFlags flags);
VKAPI_ATTR void VKAPI_CALL cmdEndQuery(VkCommandBuffer buffer, VkQueryPool pool, uint32_t query);
VKAPI_ATTR void VKAPI_CALL cmdBeginQueryIndexedEXT(VkCommandBuffer buffer, VkQueryPool pool, uint32_t query,
        VkQueryControlFlags flags, uint32_t index);
VKAPI_ATTR void VKAPI_CALL cmdEndQueryIndexedEXT(VkCommandBuffer buffer, VkQueryPool pool, uint32_t query, uint32_t index);
VKAPI_ATTR void VKAPI_CALL cmdBeginDebugUtilsLabelEXT(VkCommandBuffer buffer, const VkDebugUtilsLabelEXT* label);
VKAPI_ATTR void VKAPI_CALL cmdEndDebugUtilsLabelEXT(VkCommandBuffer buffer);
VKAPI_ATTR void VKAPI_CALL cmdDebugMarkerBeginEXT(VkCommandBuffer buffer, const VkDebugMarkerMarkerInfoEXT* marker);
VKAPI_ATTR void VKAPI_CALL cmdDebugMarkerEndEXT(VkCommandBuffer buffer);
VKAPI_ATTR void VKAPI_CALL cmdDebugMarkerInsertEXT(VkCommandBuffer buffer, const VkDebugMarkerMarkerInfoEXT* marker);
VKAPI_ATTR VkResult VKAPI_CALL debugMarkerSetObjectNameEXT(VkDevice handle, const VkDebugMarkerObjectNameInfoEXT* info);
VKAPI_ATTR VkResult VKAPI_CALL debugMarkerSetObjectTagEXT(VkDevice handle, const VkDebugMarkerObjectTagInfoEXT* info);

}
