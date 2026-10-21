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

static void markSubmitted(DeviceWrapper* device, VkCommandBuffer buffer) {
    auto it = device->commandBuffers.find(buffer);
    if (it == device->commandBuffers.end() || !it->second->recording.captured) {
        return;
    }
    it->second->recording.submitted = true;
    it->second->recording.submitSerial = ++device->submitSerial;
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
                markSubmitted(device, submits[i].pCommandBuffers[j]);
            }
        }
    }
    return result;
}

static void markSubmitted2(DeviceWrapper* device, uint32_t count, const VkSubmitInfo2* submits) {
    std::lock_guard<std::mutex> guard(stateMutex);
    for (uint32_t i = 0; i < count; ++i) {
        for (uint32_t j = 0; j < submits[i].commandBufferInfoCount; ++j) {
            markSubmitted(device, submits[i].pCommandBufferInfos[j].commandBuffer);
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
        markSubmitted2(device, count, submits);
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
        markSubmitted2(device, count, submits);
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

namespace {

struct FinishedCapture {
    uint64_t frame = 0;
    std::vector<CapturedBuffer> buffers;
    bool queriesRanOut = false;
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
    return capture;
}

static void finishCapture(DeviceWrapper* device, FinishedCapture& capture) {
    size_t draws = 0;
    for (const auto& captured : capture.buffers) {
        draws += captured.draws.size();
    }
    platform::logInfo("frame %" PRIu64 ": captured %zu draws in %zu command buffers", capture.frame, draws, capture.buffers.size());
    bool readBack = false;
    for (const auto& captured : capture.buffers) {
        readBack = readBack || captured.queriesUsed;
    }
    if (readBack) {
        VkResult idle = device->next.DeviceWaitIdle(device->handle);
        if (idle != VK_SUCCESS) {
            platform::logError("vkDeviceWaitIdle returned %d", idle);
        }
    }
    for (auto& captured : capture.buffers) {
        readVisibleSamples(device, captured);
    }
    if (capture.queriesRanOut) {
        platform::logInfo("frame %" PRIu64 ": some draws had no query slot", capture.frame);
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
            }
        }
        if (starting) {
            platform::logInfo("capturing frame %" PRIu64, startedFrame);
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
