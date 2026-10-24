#include "hooks.h"
#include "platform.h"
#include "state.h"
#include <algorithm>
#include <cinttypes>
#include <new>
#include <optional>
#include <utility>

namespace ppt {

// Saves a captured, submitted recording's draws in capturedBuffers until the
// frame ends. Called at the end of the captured frame and before a
// command buffer is reset, re-begun or freed; the caller then clears captured.
void keepCapturedDraws(DeviceWrapper* device, VkCommandBuffer buffer, CommandBufferWrapper::Recording& recording) {
    try {
        if (recording.captured && recording.submitted) {
            device->capturedBuffers.push_back({buffer, recording.submitSerial, std::move(recording.draws),
                recording.drawsComplete, recording.queryPool, recording.queriesUsed});
        }
    } catch (const std::bad_alloc&) {
        platform::logError("dropped the draws of one command buffer: out of memory");
    }
}

static void markSubmitted(DeviceWrapper* device, VkQueue queue, VkCommandBuffer buffer) {
    auto it = device->commandBuffers.find(buffer);
    if (it == device->commandBuffers.end()) {
        return;
    }
    auto& recording = it->second->recording;
    applyLabels(device, queue, recording);
    if (!recording.captured) {
        return;
    }
    recording.submitted = true;
    recording.submitSerial = ++device->submitSerial;
}

VKAPI_ATTR VkResult VKAPI_CALL queueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo* submits, VkFence fence) {
    auto* device = findDevice(dispatchKey(queue));
    if (!device) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    VkResult result = device->next.QueueSubmit(queue, count, submits, fence);
    if (result == VK_SUCCESS) {
        std::lock_guard<std::mutex> guard(stateMutex);
        for (uint32_t i = 0; i < count; ++i) {
            for (uint32_t j = 0; j < submits[i].commandBufferCount; ++j) {
                markSubmitted(device, queue, submits[i].pCommandBuffers[j]);
            }
        }
    }
    return result;
}

static void markSubmitted2(DeviceWrapper* device, VkQueue queue, uint32_t count, const VkSubmitInfo2* submits) {
    std::lock_guard<std::mutex> guard(stateMutex);
    for (uint32_t i = 0; i < count; ++i) {
        for (uint32_t j = 0; j < submits[i].commandBufferInfoCount; ++j) {
            markSubmitted(device, queue, submits[i].pCommandBufferInfos[j].commandBuffer);
        }
    }
}

VKAPI_ATTR VkResult VKAPI_CALL queueSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2* submits, VkFence fence) {
    auto* device = findDevice(dispatchKey(queue));
    if (!device) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    VkResult result = device->next.QueueSubmit2(queue, count, submits, fence);
    if (result == VK_SUCCESS) {
        markSubmitted2(device, queue, count, submits);
    }
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL queueSubmit2KHR(VkQueue queue, uint32_t count, const VkSubmitInfo2* submits, VkFence fence) {
    auto* device = findDevice(dispatchKey(queue));
    if (!device) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    VkResult result = device->next.QueueSubmit2KHR(queue, count, submits, fence);
    if (result == VK_SUCCESS) {
        markSubmitted2(device, queue, count, submits);
    }
    return result;
}

static void readVisibleSamples(DeviceWrapper* device, CapturedBuffer& captured) {
    if (!captured.queryPool || !captured.queriesUsed) {
        return;
    }
    std::vector<uint64_t> results;
    try {
        results.resize(2 * size_t(captured.queriesUsed));
    } catch (const std::bad_alloc&) {
        platform::logError("no visible samples for one command buffer: out of memory");
        return;
    }
    VkResult result = device->next.GetQueryPoolResults(device->handle, captured.queryPool, 0, captured.queriesUsed,
        results.size() * sizeof(uint64_t), results.data(), 2 * sizeof(uint64_t),
        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    if (result != VK_SUCCESS && result != VK_NOT_READY) {
        return;
    }
    for (auto& draw : captured.draws) {
        if (draw.querySlot && results[2 * *draw.querySlot + 1]) {
            draw.visibleSamples = results[2 * *draw.querySlot];
        }
    }
}

static ArgsBuffer createArgsBuffer(DeviceWrapper* device, uint32_t capacity) {
    const auto& next = device->next;
    if (!next.CreateBuffer || !next.DestroyBuffer || !next.GetBufferMemoryRequirements || !next.AllocateMemory ||
        !next.FreeMemory || !next.BindBufferMemory || !next.MapMemory) {
        return {};
    }
    std::vector<uint32_t> families;
    for (uint32_t i = 0; i < device->queueFamilies.size(); ++i) {
        if (device->queueFamilies[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            families.push_back(i);
        }
    }
    VkBufferCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = capacity * kArgsSize;
    info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    info.sharingMode = families.size() > 1 ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE;
    if (families.size() > 1) {
        info.queueFamilyIndexCount = uint32_t(families.size());
        info.pQueueFamilyIndices = families.data();
    }
    ArgsBuffer args;
    VkBuffer buffer = VK_NULL_HANDLE;
    if (next.CreateBuffer(device->handle, &info, nullptr, &buffer) != VK_SUCCESS) {
        return {};
    }
    args.buffer = {buffer, VkBufferDeleter{next.DestroyBuffer, device->handle}};
    VkMemoryRequirements requirements{};
    next.GetBufferMemoryRequirements(device->handle, buffer, &requirements);
    const auto& types = device->memoryProperties.memoryTypes;
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < device->memoryProperties.memoryTypeCount; ++i) {
        VkMemoryPropertyFlags flags = types[i].propertyFlags;
        if (!(requirements.memoryTypeBits & (1u << i)) || !(flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) ||
            !(flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
            continue;
        }
        if (type == UINT32_MAX || ((flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) &&
                !(types[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT))) {
            type = i;
        }
    }
    if (type == UINT32_MAX) {
        return {};
    }
    VkMemoryAllocateInfo allocation{};
    allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = type;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    if (next.AllocateMemory(device->handle, &allocation, nullptr, &memory) != VK_SUCCESS) {
        return {};
    }
    args.memory = {memory, VkDeviceMemoryDeleter{next.FreeMemory, device->handle}};
    void* mapped = nullptr;
    if (next.BindBufferMemory(device->handle, buffer, memory, 0) != VK_SUCCESS ||
        next.MapMemory(device->handle, memory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) {
        return {};
    }
    args.mapped = static_cast<const uint32_t*>(mapped);
    return args;
}

static void readIndirectArgs(const uint32_t* args, CapturedBuffer& captured) {
    if (!args) {
        return;
    }
    for (auto& draw : captured.draws) {
        if (!draw.argsSlot) {
            continue;
        }
        draw.count = args[2 * *draw.argsSlot];
        draw.instances = args[2 * *draw.argsSlot + 1];
        draw.primitives = primitiveCount(draw.topology, *draw.count, *draw.instances, draw.mayRestart);
    }
}

namespace {

struct FinishedCapture {
    uint64_t frame = 0;
    std::vector<CapturedBuffer> buffers;
    bool queriesRanOut = false;
    const uint32_t* args = nullptr;
    uint32_t argsUsed = 0;
    bool argsRanOut = false;
};

} // namespace

static FinishedCapture takeCapture(DeviceWrapper* device, const std::lock_guard<std::mutex>&) {
    FinishedCapture capture;
    for (auto& entry : device->commandBuffers) {
        keepCapturedDraws(device, entry.first, entry.second->recording);
        entry.second->recording.captured = false;
    }
    capture.frame = device->captureFrame;
    capture.buffers = std::move(device->capturedBuffers);
    device->capturedBuffers.clear();
    device->capturing = false;
    capture.queriesRanOut = device->queriesRanOut;
    if (capture.queriesRanOut) {
        device->queryCapacity = std::min<uint32_t>(device->queryCapacity * 2, 1u << 16);
    }
    device->queriesRanOut = false;
    capture.args = device->argsMapped;
    capture.argsUsed = device->argsUsed;
    capture.argsRanOut = device->argsRanOut;
    if (capture.argsRanOut) {
        device->argsCapacity = std::min<uint32_t>(device->argsCapacity * 2, 1u << 16);
    }
    device->argsBuffer = VK_NULL_HANDLE;
    device->argsMapped = nullptr;
    device->argsUsed = 0;
    device->argsRanOut = false;
    return capture;
}

static void startCapture(DeviceWrapper* device, uint64_t frame, uint32_t argsCapacity) {
    platform::logInfo("capturing frame %" PRIu64, frame);
    try {
        ArgsBuffer buffer = createArgsBuffer(device, argsCapacity);
        if (!buffer.mapped) {
            return;
        }
        std::lock_guard<std::mutex> guard(stateMutex);
        if (device->capturing && device->captureFrame == frame) {
            device->layerArgsBuffers.push_back(std::move(buffer));
            device->argsBuffer = device->layerArgsBuffers.back().buffer.get();
            device->argsMapped = device->layerArgsBuffers.back().mapped;
        }
    } catch (const std::bad_alloc&) {
        platform::logError("frame %" PRIu64 ": indirect draws will have no arguments: out of memory", frame);
    }
}

static void finishCapture(DeviceWrapper* device, FinishedCapture& capture) {
    size_t draws = 0;
    for (const auto& captured : capture.buffers) {
        draws += captured.draws.size();
    }
    platform::logInfo("frame %" PRIu64 ": captured %zu draws in %zu command buffers", capture.frame, draws, capture.buffers.size());
    bool readBack = capture.argsUsed;
    for (const auto& captured : capture.buffers) {
        readBack = readBack || captured.queriesUsed;
    }
    if (readBack) {
        VkResult idle = device->next.DeviceWaitIdle(device->handle);
        if (idle != VK_SUCCESS) {
            platform::logError("vkDeviceWaitIdle returned %d", idle);
            capture.args = nullptr;
        }
    }
    for (auto& captured : capture.buffers) {
        readVisibleSamples(device, captured);
        readIndirectArgs(capture.args, captured);
    }
    if (capture.queriesRanOut) {
        platform::logInfo("frame %" PRIu64 ": some draws had no query slot", capture.frame);
    }
    if (capture.argsRanOut) {
        platform::logInfo("frame %" PRIu64 ": some indirect draws had no argument slot", capture.frame);
    }
    writeCsv(capture.buffers, capture.frame);
}

// Each present ends a frame. The first one only records the trigger's
// value, so a value left from an earlier run does not start a capture.
static void frameBoundary(DeviceWrapper* device) {
    try {
        std::string trigger = platform::getProp("trigger");
        std::optional<FinishedCapture> finished;
        bool starting = false;
        uint64_t startedFrame = 0;
        uint32_t argsCapacity = 0;
        {
            std::lock_guard<std::mutex> guard(stateMutex);
            ++device->frame;
            if (device->capturing) {
                finished = takeCapture(device, guard);
            }
            if (!device->triggerSeen) {
                device->triggerSeen = true;
                device->lastTrigger = trigger;
            } else if (trigger != device->lastTrigger) {
                device->lastTrigger = trigger;
                starting = !trigger.empty() && trigger != "0";
            }
            if (starting) {
                device->capturing = true;
                device->captureFrame = startedFrame = device->frame;
                argsCapacity = device->argsCapacity;
            }
        }
        if (starting) {
            startCapture(device, startedFrame, argsCapacity);
        }
        if (finished) {
            finishCapture(device, *finished);
        }
    } catch (const std::bad_alloc&) {
        platform::logError("frame boundary skipped: out of memory");
    }
}

VKAPI_ATTR VkResult VKAPI_CALL queuePresentKHR(VkQueue queue, const VkPresentInfoKHR* info) {
    auto* device = findDevice(dispatchKey(queue));
    if (!device) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    VkResult result = device->next.QueuePresentKHR(queue, info);
    frameBoundary(device);
    return result;
}

}
