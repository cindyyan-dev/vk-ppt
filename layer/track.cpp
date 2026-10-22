#include "hooks.h"
#include "platform.h"
#include "state.h"
#include <new>

namespace ppt {

VKAPI_ATTR VkResult VKAPI_CALL createGraphicsPipelines(VkDevice handle, VkPipelineCache cache,
        uint32_t count, const VkGraphicsPipelineCreateInfo* infos, const VkAllocationCallbacks* allocator,
        VkPipeline* pipelines) {
    auto* device = findDevice(dispatchKey(handle));
    if (!device) {
        for (uint32_t i = 0; i < count; ++i) {
            pipelines[i] = VK_NULL_HANDLE;
        }
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    VkResult result = device->next.CreateGraphicsPipelines(handle, cache, count, infos, allocator, pipelines);
    try {
        std::lock_guard<std::mutex> guard(stateMutex);
        for (uint32_t i = 0; i < count; ++i) {
            if (pipelines[i]) {
                device->pipelines.emplace(pipelines[i], pipelineAssembly(infos[i]));
            }
        }
    } catch (const std::bad_alloc&) {
        // Out of memory: the pipelines are not kept, so draws with them have an unknown topology.
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL destroyPipeline(VkDevice handle, VkPipeline pipeline, const VkAllocationCallbacks* allocator) {
    auto* device = findDevice(dispatchKey(handle));
    if (!device) {
        return;
    }
    {
        std::lock_guard<std::mutex> guard(stateMutex);
        device->pipelines.erase(pipeline);
    }
    device->next.DestroyPipeline(handle, pipeline, allocator);
}

VKAPI_ATTR void VKAPI_CALL cmdBindPipeline(VkCommandBuffer buffer, VkPipelineBindPoint point, VkPipeline pipeline) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return;
    }
    if (point == VK_PIPELINE_BIND_POINT_GRAPHICS) {
        std::lock_guard<std::mutex> guard(stateMutex);
        auto cb = device->commandBuffers.find(buffer);
        if (cb != device->commandBuffers.end()) {
            auto it = device->pipelines.find(pipeline);
            cb->second->recording.assembly = it == device->pipelines.end() ? InputAssembly{} : it->second;
            cb->second->recording.pipeline = pipeline;
        }
    }
    device->next.CmdBindPipeline(buffer, point, pipeline);
}

static void recordPrimitiveTopology(DeviceWrapper* device, VkCommandBuffer buffer, VkPrimitiveTopology topology) {
    std::lock_guard<std::mutex> guard(stateMutex);
    auto cb = device->commandBuffers.find(buffer);
    if (cb != device->commandBuffers.end()) {
        cb->second->recording.dynamicTopology = topology;
    }
}

VKAPI_ATTR void VKAPI_CALL cmdSetPrimitiveTopology(VkCommandBuffer buffer, VkPrimitiveTopology topology) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return;
    }
    recordPrimitiveTopology(device, buffer, topology);
    device->next.CmdSetPrimitiveTopology(buffer, topology);
}

VKAPI_ATTR void VKAPI_CALL cmdSetPrimitiveTopologyEXT(VkCommandBuffer buffer, VkPrimitiveTopology topology) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return;
    }
    recordPrimitiveTopology(device, buffer, topology);
    device->next.CmdSetPrimitiveTopologyEXT(buffer, topology);
}

VKAPI_ATTR void VKAPI_CALL cmdBindShadersEXT(VkCommandBuffer buffer, uint32_t count,
        const VkShaderStageFlagBits* stages, const VkShaderEXT* shaders) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (stages[i] == VK_SHADER_STAGE_COMPUTE_BIT) {
            continue;
        }
        std::lock_guard<std::mutex> guard(stateMutex);
        auto cb = device->commandBuffers.find(buffer);
        if (cb != device->commandBuffers.end()) {
            cb->second->recording.assembly = {};
            cb->second->recording.pipeline = VK_NULL_HANDLE;
        }
        break;
    }
    device->next.CmdBindShadersEXT(buffer, count, stages, shaders);
}

static void recordIndexBuffer(DeviceWrapper* device, VkCommandBuffer buffer, VkBuffer indexBuffer, VkDeviceSize offset) {
    std::lock_guard<std::mutex> guard(stateMutex);
    auto cb = device->commandBuffers.find(buffer);
    if (cb != device->commandBuffers.end()) {
        cb->second->recording.indexBuffer = indexBuffer;
        cb->second->recording.indexOffset = offset;
    }
}

VKAPI_ATTR void VKAPI_CALL cmdBindIndexBuffer(VkCommandBuffer buffer, VkBuffer indexBuffer, VkDeviceSize offset,
        VkIndexType indexType) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return;
    }
    recordIndexBuffer(device, buffer, indexBuffer, offset);
    device->next.CmdBindIndexBuffer(buffer, indexBuffer, offset, indexType);
}

VKAPI_ATTR void VKAPI_CALL cmdBindIndexBuffer2(VkCommandBuffer buffer, VkBuffer indexBuffer, VkDeviceSize offset,
        VkDeviceSize size, VkIndexType indexType) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return;
    }
    recordIndexBuffer(device, buffer, indexBuffer, offset);
    device->next.CmdBindIndexBuffer2(buffer, indexBuffer, offset, size, indexType);
}

VKAPI_ATTR void VKAPI_CALL cmdBindIndexBuffer2KHR(VkCommandBuffer buffer, VkBuffer indexBuffer, VkDeviceSize offset,
        VkDeviceSize size, VkIndexType indexType) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return;
    }
    recordIndexBuffer(device, buffer, indexBuffer, offset);
    device->next.CmdBindIndexBuffer2KHR(buffer, indexBuffer, offset, size, indexType);
}

static void recordRenderPass(DeviceWrapper* device, VkRenderPass renderPass, bool multiview) {
    if (multiview) {
        return;
    }
    try {
        std::lock_guard<std::mutex> guard(stateMutex);
        device->singleViewRenderPasses.insert(renderPass);
    } catch (const std::bad_alloc&) {
        // Out of memory: the render pass is not kept, so it is treated like a multiview one
        // and draws inside its instances are not measured.
    }
}

VKAPI_ATTR VkResult VKAPI_CALL createRenderPass(VkDevice handle, const VkRenderPassCreateInfo* info,
        const VkAllocationCallbacks* allocator, VkRenderPass* renderPass) {
    auto* device = findDevice(dispatchKey(handle));
    if (!device) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    VkResult result = device->next.CreateRenderPass(handle, info, allocator, renderPass);
    if (result != VK_SUCCESS) {
        return result;
    }
    bool multiview = false;
    for (auto* node = static_cast<const VkBaseInStructure*>(info->pNext); node; node = node->pNext) {
        if (node->sType != VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO) {
            continue;
        }
        auto* views = reinterpret_cast<const VkRenderPassMultiviewCreateInfo*>(node);
        multiview = views->subpassCount && views->pViewMasks[0];
    }
    recordRenderPass(device, *renderPass, multiview);
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL createRenderPass2(VkDevice handle, const VkRenderPassCreateInfo2* info,
        const VkAllocationCallbacks* allocator, VkRenderPass* renderPass) {
    auto* device = findDevice(dispatchKey(handle));
    if (!device) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    VkResult result = device->next.CreateRenderPass2(handle, info, allocator, renderPass);
    if (result == VK_SUCCESS) {
        recordRenderPass(device, *renderPass, info->subpassCount && info->pSubpasses[0].viewMask);
    }
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL createRenderPass2KHR(VkDevice handle, const VkRenderPassCreateInfo2* info,
        const VkAllocationCallbacks* allocator, VkRenderPass* renderPass) {
    auto* device = findDevice(dispatchKey(handle));
    if (!device) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    VkResult result = device->next.CreateRenderPass2KHR(handle, info, allocator, renderPass);
    if (result == VK_SUCCESS) {
        recordRenderPass(device, *renderPass, info->subpassCount && info->pSubpasses[0].viewMask);
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL destroyRenderPass(VkDevice handle, VkRenderPass renderPass,
        const VkAllocationCallbacks* allocator) {
    auto* device = findDevice(dispatchKey(handle));
    if (!device) {
        return;
    }
    {
        std::lock_guard<std::mutex> guard(stateMutex);
        device->singleViewRenderPasses.erase(renderPass);
    }
    device->next.DestroyRenderPass(handle, renderPass, allocator);
}

// vkCmdBeginRendering is not hooked, so draws inside dynamic rendering
// never count as inside a single-view render pass.
static void recordPassInstance(DeviceWrapper* device, VkCommandBuffer buffer, VkRenderPass renderPass) {
    std::lock_guard<std::mutex> guard(stateMutex);
    auto cb = device->commandBuffers.find(buffer);
    if (cb == device->commandBuffers.end()) {
        return;
    }
    cb->second->recording.inRenderPass = true;
    cb->second->recording.inSingleViewPass = device->singleViewRenderPasses.count(renderPass);
}

static std::vector<ArgsCopy> endPassInstance(DeviceWrapper* device, VkCommandBuffer buffer) {
    std::vector<ArgsCopy> copies;
    std::lock_guard<std::mutex> guard(stateMutex);
    auto cb = device->commandBuffers.find(buffer);
    if (cb == device->commandBuffers.end()) {
        return copies;
    }
    cb->second->recording.inRenderPass = false;
    cb->second->recording.inSingleViewPass = false;
    copies.swap(cb->second->recording.argsCopies);
    return copies;
}

VKAPI_ATTR void VKAPI_CALL cmdBeginRenderPass(VkCommandBuffer buffer, const VkRenderPassBeginInfo* info,
        VkSubpassContents contents) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return;
    }
    recordPassInstance(device, buffer, info->renderPass);
    device->next.CmdBeginRenderPass(buffer, info, contents);
}

VKAPI_ATTR void VKAPI_CALL cmdBeginRenderPass2(VkCommandBuffer buffer, const VkRenderPassBeginInfo* info,
        const VkSubpassBeginInfo* subpassBegin) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return;
    }
    recordPassInstance(device, buffer, info->renderPass);
    device->next.CmdBeginRenderPass2(buffer, info, subpassBegin);
}

VKAPI_ATTR void VKAPI_CALL cmdBeginRenderPass2KHR(VkCommandBuffer buffer, const VkRenderPassBeginInfo* info,
        const VkSubpassBeginInfo* subpassBegin) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return;
    }
    recordPassInstance(device, buffer, info->renderPass);
    device->next.CmdBeginRenderPass2KHR(buffer, info, subpassBegin);
}

VKAPI_ATTR void VKAPI_CALL cmdEndRenderPass(VkCommandBuffer buffer) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return;
    }
    auto copies = endPassInstance(device, buffer);
    device->next.CmdEndRenderPass(buffer);
    recordArgsCopies(device, buffer, copies);
}

VKAPI_ATTR void VKAPI_CALL cmdEndRenderPass2(VkCommandBuffer buffer, const VkSubpassEndInfo* subpassEnd) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return;
    }
    auto copies = endPassInstance(device, buffer);
    device->next.CmdEndRenderPass2(buffer, subpassEnd);
    recordArgsCopies(device, buffer, copies);
}

VKAPI_ATTR void VKAPI_CALL cmdEndRenderPass2KHR(VkCommandBuffer buffer, const VkSubpassEndInfo* subpassEnd) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return;
    }
    auto copies = endPassInstance(device, buffer);
    device->next.CmdEndRenderPass2KHR(buffer, subpassEnd);
    recordArgsCopies(device, buffer, copies);
}

VKAPI_ATTR VkResult VKAPI_CALL createQueryPool(VkDevice handle, const VkQueryPoolCreateInfo* info,
        const VkAllocationCallbacks* allocator, VkQueryPool* pool) {
    auto* device = findDevice(dispatchKey(handle));
    if (!device) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    VkResult result = device->next.CreateQueryPool(handle, info, allocator, pool);
    if (result != VK_SUCCESS || info->queryType == VK_QUERY_TYPE_OCCLUSION) {
        return result;
    }
    try {
        std::lock_guard<std::mutex> guard(stateMutex);
        device->appNonOcclusionPools.insert(*pool);
    } catch (const std::bad_alloc&) {
        // Out of memory: the pool is not kept, so it is treated as an occlusion pool:
        // the layer skips its own query while the app's is active, which is always valid.
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL destroyQueryPool(VkDevice handle, VkQueryPool pool, const VkAllocationCallbacks* allocator) {
    auto* device = findDevice(dispatchKey(handle));
    if (!device) {
        return;
    }
    {
        std::lock_guard<std::mutex> guard(stateMutex);
        device->appNonOcclusionPools.erase(pool);
    }
    device->next.DestroyQueryPool(handle, pool, allocator);
}

// Occlusion queries of one command buffer must not overlap, so the layer
// measures no draw while the app's own occlusion query is active.
static void recordAppQuery(DeviceWrapper* device, VkCommandBuffer buffer, VkQueryPool pool, bool active) {
    std::lock_guard<std::mutex> guard(stateMutex);
    auto cb = device->commandBuffers.find(buffer);
    if (cb == device->commandBuffers.end() || device->appNonOcclusionPools.count(pool)) {
        return;
    }
    cb->second->recording.appOcclusionActive = active;
}

VKAPI_ATTR void VKAPI_CALL cmdBeginQuery(VkCommandBuffer buffer, VkQueryPool pool, uint32_t query, VkQueryControlFlags flags) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return;
    }
    recordAppQuery(device, buffer, pool, true);
    device->next.CmdBeginQuery(buffer, pool, query, flags);
}

VKAPI_ATTR void VKAPI_CALL cmdEndQuery(VkCommandBuffer buffer, VkQueryPool pool, uint32_t query) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return;
    }
    recordAppQuery(device, buffer, pool, false);
    device->next.CmdEndQuery(buffer, pool, query);
}

VKAPI_ATTR void VKAPI_CALL cmdBeginQueryIndexedEXT(VkCommandBuffer buffer, VkQueryPool pool, uint32_t query,
        VkQueryControlFlags flags, uint32_t index) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return;
    }
    recordAppQuery(device, buffer, pool, true);
    device->next.CmdBeginQueryIndexedEXT(buffer, pool, query, flags, index);
}

VKAPI_ATTR void VKAPI_CALL cmdEndQueryIndexedEXT(VkCommandBuffer buffer, VkQueryPool pool, uint32_t query, uint32_t index) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return;
    }
    recordAppQuery(device, buffer, pool, false);
    device->next.CmdEndQueryIndexedEXT(buffer, pool, query, index);
}

VKAPI_ATTR VkResult VKAPI_CALL createBuffer(VkDevice handle, const VkBufferCreateInfo* info,
        const VkAllocationCallbacks* allocator, VkBuffer* buffer) {
    auto* device = findDevice(dispatchKey(handle));
    if (!device) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    const VkBufferUsageFlags2CreateInfo* usage2 = nullptr;
    for (auto* node = static_cast<const VkBaseInStructure*>(info->pNext); node; node = node->pNext) {
        if (node->sType == VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO) {
            usage2 = reinterpret_cast<const VkBufferUsageFlags2CreateInfo*>(node);
        }
    }
    VkBufferUsageFlags2 usage = usage2 ? usage2->usage : info->usage;
    const VkBufferUsageFlags2 readable = VK_BUFFER_USAGE_2_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_2_TRANSFER_SRC_BIT;
    VkResult result = device->next.CreateBuffer(handle, info, allocator, buffer);
    if (result != VK_SUCCESS || (usage & readable) != readable) {
        return result;
    }
    try {
        std::lock_guard<std::mutex> guard(stateMutex);
        device->readableIndirectBuffers.insert(*buffer);
    } catch (const std::bad_alloc&) {
        platform::logError("the draws of one indirect buffer will have no arguments: out of memory");
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL destroyBuffer(VkDevice handle, VkBuffer buffer, const VkAllocationCallbacks* allocator) {
    auto* device = findDevice(dispatchKey(handle));
    if (!device) {
        return;
    }
    {
        std::lock_guard<std::mutex> guard(stateMutex);
        device->readableIndirectBuffers.erase(buffer);
    }
    device->next.DestroyBuffer(handle, buffer, allocator);
}

}
