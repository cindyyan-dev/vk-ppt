#include "hooks.h"
#include "platform.h"
#include "state.h"
#include <new>
#include <utility>

namespace ppt {

VKAPI_ATTR VkResult VKAPI_CALL allocateCommandBuffers(VkDevice device,
        const VkCommandBufferAllocateInfo* info, VkCommandBuffer* buffers) {
    auto* record = findDevice(dispatchKey(device));
    if (!record) {
        for (uint32_t i = 0; i < info->commandBufferCount; ++i) {
            buffers[i] = VK_NULL_HANDLE;
        }
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    VkResult result = record->next.AllocateCommandBuffers(device, info, buffers);
    if (result != VK_SUCCESS || info->level != VK_COMMAND_BUFFER_LEVEL_PRIMARY) {
        return result;
    }
    uint32_t registered = 0;
    try {
        std::lock_guard<std::mutex> guard(stateMutex);
        for (; registered < info->commandBufferCount; ++registered) {
            auto buffer = std::make_unique<CommandBufferWrapper>(info->commandPool);
            // Live command buffer handles are unique within the device.
            record->commandBuffers.emplace(buffers[registered], std::move(buffer));
        }
    } catch (const std::bad_alloc&) {
        {
            std::lock_guard<std::mutex> guard(stateMutex);
            for (uint32_t i = 0; i < registered; ++i) {
                record->commandBuffers.erase(buffers[i]);
            }
        }
        // Roll back this entire downstream batch, leaving older allocations intact.
        record->next.FreeCommandBuffers(device, info->commandPool, info->commandBufferCount, buffers);
        for (uint32_t i = 0; i < info->commandBufferCount; ++i) {
            buffers[i] = VK_NULL_HANDLE;
        }
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL freeCommandBuffers(VkDevice device, VkCommandPool pool,
        uint32_t count, const VkCommandBuffer* buffers) {
    auto* record = findDevice(dispatchKey(device));
    if (!record) {
        return;
    }
    {
        std::lock_guard<std::mutex> guard(stateMutex);
        for (uint32_t i = 0; i < count; ++i) {
            auto it = record->commandBuffers.find(buffers[i]);
            if (it == record->commandBuffers.end()) {
                continue;
            }
            keepCapturedDraws(record, it->first, it->second->recording);
            record->commandBuffers.erase(it);
        }
    }
    record->next.FreeCommandBuffers(device, pool, count, buffers);
}

VKAPI_ATTR void VKAPI_CALL destroyCommandPool(VkDevice device, VkCommandPool pool,
        const VkAllocationCallbacks* allocator) {
    auto* record = findDevice(dispatchKey(device));
    if (!record) {
        return;
    }
    {
        std::lock_guard<std::mutex> guard(stateMutex);
        for (auto it = record->commandBuffers.begin(); it != record->commandBuffers.end();) {
            if (it->second->pool == pool) {
                keepCapturedDraws(record, it->first, it->second->recording);
                it = record->commandBuffers.erase(it);
            } else {
                ++it;
            }
        }
        record->measurableCommandPools.erase(pool);
    }
    record->next.DestroyCommandPool(device, pool, allocator);
}

VKAPI_ATTR VkResult VKAPI_CALL createCommandPool(VkDevice handle, const VkCommandPoolCreateInfo* info,
        const VkAllocationCallbacks* allocator, VkCommandPool* pool) {
    auto* device = findDevice(dispatchKey(handle));
    if (!device) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    VkResult result = device->next.CreateCommandPool(handle, info, allocator, pool);
    if (result != VK_SUCCESS || (info->flags & VK_COMMAND_POOL_CREATE_PROTECTED_BIT) ||
        info->queueFamilyIndex >= device->queueFamilies.size() ||
        !(device->queueFamilies[info->queueFamilyIndex].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
        return result;
    }
    try {
        std::lock_guard<std::mutex> guard(stateMutex);
        device->measurableCommandPools.insert(*pool);
    } catch (const std::bad_alloc&) {
        platform::logError("one command pool will not be measured: out of memory");
    }
    return result;
}

static VkQueryPool createOcclusionPool(DeviceWrapper* device, uint32_t capacity) {
    VkQueryPoolCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    info.queryType = VK_QUERY_TYPE_OCCLUSION;
    info.queryCount = capacity;
    VkQueryPool pool = VK_NULL_HANDLE;
    if (device->next.CreateQueryPool(device->handle, &info, nullptr, &pool) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return pool;
}

VKAPI_ATTR VkResult VKAPI_CALL beginCommandBuffer(VkCommandBuffer buffer,
        const VkCommandBufferBeginInfo* info) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    bool measurable = false;
    bool measure = false;
    uint32_t capacity = 0;
    {
        std::lock_guard<std::mutex> guard(stateMutex);
        auto it = device->commandBuffers.find(buffer);
        // No queries in a protected command buffer, and none in a
        // simultaneous-use one: copies running at once would share the slots.
        measurable = it != device->commandBuffers.end() && device->capturing &&
            device->measurableCommandPools.count(it->second->pool) &&
            !(info && (info->flags & VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT));
        measure = measurable && device->occlusionQueryPrecise;
        capacity = device->queryCapacity;
    }
    UniqueVkQueryPool pool = VK_NULL_HANDLE;
    if (measure) {
        pool = {createOcclusionPool(device, capacity), VkQueryPoolDeleter{device->next.DestroyQueryPool, device->handle}};
    }
    VkResult result = device->next.BeginCommandBuffer(buffer, info);
    VkQueryPool resetPool = VK_NULL_HANDLE;
    if (result == VK_SUCCESS) {
        std::lock_guard<std::mutex> guard(stateMutex);
        auto it = device->commandBuffers.find(buffer);
        if (it != device->commandBuffers.end()) {
            auto& recording = it->second->recording;
            keepCapturedDraws(device, buffer, recording);
            recording.clear();
            recording.captured = device->capturing;
            recording.readsIndirectArgs = recording.captured && measurable;
            if (recording.captured && pool) {
                try {
                    device->layerQueryPools.push_back(std::move(pool));
                    recording.queryPool = resetPool = device->layerQueryPools.back().get();
                    recording.queryCapacity = capacity;
                } catch (const std::bad_alloc&) {
                    platform::logError("recorded one command buffer without queries: out of memory");
                }
            }
        }
    }
    if (resetPool) {
        device->next.CmdResetQueryPool(buffer, resetPool, 0, capacity);
    }
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL resetCommandBuffer(VkCommandBuffer buffer, VkCommandBufferResetFlags flags) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    VkResult result = device->next.ResetCommandBuffer(buffer, flags);
    if (result == VK_SUCCESS) {
        std::lock_guard<std::mutex> guard(stateMutex);
        auto it = device->commandBuffers.find(buffer);
        if (it != device->commandBuffers.end()) {
            keepCapturedDraws(device, buffer, it->second->recording);
            it->second->recording.clear();
        }
    }
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL resetCommandPool(VkDevice handle, VkCommandPool pool,
        VkCommandPoolResetFlags flags) {
    auto* device = findDevice(dispatchKey(handle));
    if (!device) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    VkResult result = device->next.ResetCommandPool(handle, pool, flags);
    if (result == VK_SUCCESS) {
        std::lock_guard<std::mutex> guard(stateMutex);
        for (auto& entry : device->commandBuffers) {
            if (entry.second->pool == pool) {
                keepCapturedDraws(device, entry.first, entry.second->recording);
                entry.second->recording.clear();
            }
        }
    }
    return result;
}

namespace {

struct DrawQuery {
    VkQueryPool pool = VK_NULL_HANDLE;
    uint32_t slot = 0;
};

struct IndirectDraw {
    VkBuffer buffer;
    VkDeviceSize offset;
    uint32_t drawCount;
};

} // namespace

// Returns the query to wrap the draw in, or no pool if the draw is not measured.
static DrawQuery recordDrawAndQuery(DeviceWrapper* device, VkCommandBuffer buffer, uint32_t count, uint32_t instanceCount, bool indexed,
        std::optional<uint32_t> firstIndex, const IndirectDraw* indirect = nullptr) {
    std::lock_guard<std::mutex> guard(stateMutex);
    auto it = device->commandBuffers.find(buffer);
    if (it == device->commandBuffers.end()) {
        return {};
    }
    auto& recording = it->second->recording;
    if (!recording.captured || !recording.drawsComplete) {
        return {};
    }
    DrawRecord draw;
    draw.indexed = indexed;
    draw.indirect = indirect != nullptr;
    draw.topology = recording.assembly.topologyIsDynamic ? recording.dynamicTopology : recording.assembly.topology;
    draw.mayRestart = indexed && recording.assembly.mayRestart;
    draw.pipeline = recording.pipeline;
    draw.indexBuffer = recording.indexBuffer;
    draw.indexOffset = recording.indexOffset;
    draw.firstIndex = firstIndex;
    if (recording.pass) {
        draw.pass = recording.pass;
        draw.subpass = recording.subpass;
        draw.subpassInfo = recording.subpassInfo;
        draw.extent = recording.extent;
    }
    if (!indirect) {
        draw.count = count;
        draw.instances = instanceCount;
        draw.primitives = primitiveCount(draw.topology, count, instanceCount, draw.mayRestart);
    } else {
        draw.drawCount = indirect->drawCount;
        if (!indirect->drawCount) {
            draw.primitives = 0;
        } else if (indirect->drawCount == 1 && recording.readsIndirectArgs && recording.inRenderPass &&
                device->argsBuffer && device->readableIndirectBuffers.count(indirect->buffer)) {
            if (device->argsUsed < device->argsCapacity) {
                draw.argsSlot = device->argsUsed++;
            } else {
                device->argsRanOut = true;
            }
        }
    }
    DrawQuery query;
    if (recording.queryPool && recording.inSingleViewPass && !recording.appOcclusionActive) {
        if (recording.queriesUsed < recording.queryCapacity) {
            query = {recording.queryPool, recording.queriesUsed++};
            draw.querySlot = query.slot;
        } else {
            device->queriesRanOut = true;
        }
    }
    try {
        if (!recording.labels.empty()) {
            draw.localLabel = recording.labels.back();
            draw.localPath = joinLabels(recording.labels, recording.labels.size());
        }
        draw.labelPops = recording.labelPops;
        draw.labelDepth = uint32_t(recording.labels.size());
        if (draw.argsSlot) {
            recording.argsCopies.push_back({indirect->buffer, indirect->offset, device->argsBuffer, *draw.argsSlot});
        }
        recording.draws.push_back(std::move(draw));
    } catch (const std::bad_alloc&) {
        recording.drawsComplete = false;
        return {};
    }
    return query;
}

VKAPI_ATTR void VKAPI_CALL cmdDraw(VkCommandBuffer buffer, uint32_t vertices, uint32_t instanceCount,
        uint32_t firstVertex, uint32_t firstInstance) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return;
    }
    DrawQuery query = recordDrawAndQuery(device, buffer, vertices, instanceCount, false, std::nullopt);
    if (query.pool) {
        device->next.CmdBeginQuery(buffer, query.pool, query.slot, VK_QUERY_CONTROL_PRECISE_BIT);
    }
    device->next.CmdDraw(buffer, vertices, instanceCount, firstVertex, firstInstance);
    if (query.pool) {
        device->next.CmdEndQuery(buffer, query.pool, query.slot);
    }
}

VKAPI_ATTR void VKAPI_CALL cmdDrawIndexed(VkCommandBuffer buffer, uint32_t indices, uint32_t instanceCount,
        uint32_t firstIndex, int32_t vertexOffset, uint32_t firstInstance) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return;
    }
    DrawQuery query = recordDrawAndQuery(device, buffer, indices, instanceCount, true, firstIndex);
    if (query.pool) {
        device->next.CmdBeginQuery(buffer, query.pool, query.slot, VK_QUERY_CONTROL_PRECISE_BIT);
    }
    device->next.CmdDrawIndexed(buffer, indices, instanceCount, firstIndex, vertexOffset, firstInstance);
    if (query.pool) {
        device->next.CmdEndQuery(buffer, query.pool, query.slot);
    }
}

VKAPI_ATTR void VKAPI_CALL cmdDrawIndirect(VkCommandBuffer buffer, VkBuffer args, VkDeviceSize offset,
        uint32_t drawCount, uint32_t stride) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return;
    }
    IndirectDraw indirect{args, offset, drawCount};
    DrawQuery query = recordDrawAndQuery(device, buffer, 0, 0, false, std::nullopt, &indirect);
    if (query.pool) {
        device->next.CmdBeginQuery(buffer, query.pool, query.slot, VK_QUERY_CONTROL_PRECISE_BIT);
    }
    device->next.CmdDrawIndirect(buffer, args, offset, drawCount, stride);
    if (query.pool) {
        device->next.CmdEndQuery(buffer, query.pool, query.slot);
    }
}

VKAPI_ATTR void VKAPI_CALL cmdDrawIndexedIndirect(VkCommandBuffer buffer, VkBuffer args, VkDeviceSize offset,
        uint32_t drawCount, uint32_t stride) {
    auto* device = findDevice(dispatchKey(buffer));
    if (!device) {
        return;
    }
    IndirectDraw indirect{args, offset, drawCount};
    DrawQuery query = recordDrawAndQuery(device, buffer, 0, 0, true, std::nullopt, &indirect);
    if (query.pool) {
        device->next.CmdBeginQuery(buffer, query.pool, query.slot, VK_QUERY_CONTROL_PRECISE_BIT);
    }
    device->next.CmdDrawIndexedIndirect(buffer, args, offset, drawCount, stride);
    if (query.pool) {
        device->next.CmdEndQuery(buffer, query.pool, query.slot);
    }
}

// Transfer commands are not allowed inside a render pass,
// so the copies are recorded after it ends.
// The first barrier waits for earlier commands to finish
// and makes their writes visible to the copies.
// The second barrier keeps later commands from overwriting the arguments,
// and lets the CPU read the copied values.
void recordArgsCopies(DeviceWrapper* device, VkCommandBuffer buffer, const std::vector<ArgsCopy>& copies) {
    if (copies.empty()) {
        return;
    }
    VkMemoryBarrier before{};
    before.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    before.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    before.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    device->next.CmdPipelineBarrier(buffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 1, &before, 0, nullptr, 0, nullptr);
    for (const auto& copy : copies) {
        VkBufferCopy region{copy.offset, VkDeviceSize(copy.slot) * kArgsSize, kArgsSize};
        device->next.CmdCopyBuffer(buffer, copy.source, copy.destination, 1, &region);
    }
    VkMemoryBarrier after{};
    after.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    after.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    after.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
    device->next.CmdPipelineBarrier(buffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &after, 0, nullptr, 0, nullptr);
}

}
