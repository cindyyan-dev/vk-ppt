#pragma once

#include "primitives.h"
#include <vulkan/vulkan.h>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace ppt {

// Filled once when the instance or device is created,
// not looked up by name on every call.
#define PPT_INSTANCE_FUNCS(X) X(DestroyInstance) X(EnumerateDeviceExtensionProperties) \
    X(GetPhysicalDeviceFeatures)
#define PPT_DEVICE_FUNCS(X) \
    X(DestroyDevice) X(AllocateCommandBuffers) X(FreeCommandBuffers) X(DestroyCommandPool) \
    X(BeginCommandBuffer) X(ResetCommandBuffer) X(ResetCommandPool) \
    X(CreateGraphicsPipelines) X(DestroyPipeline) X(CmdBindPipeline) X(CmdDraw) X(CmdDrawIndexed) \
    X(CmdSetPrimitiveTopology) X(CmdSetPrimitiveTopologyEXT) X(CmdBindShadersEXT) \
    X(CmdBindIndexBuffer) X(CmdBindIndexBuffer2) X(CmdBindIndexBuffer2KHR) \
    X(QueueSubmit) X(QueueSubmit2) X(QueueSubmit2KHR) X(QueuePresentKHR)

struct InstanceFns {
#define X(name) PFN_vk##name name = nullptr;
    PPT_INSTANCE_FUNCS(X)
#undef X
};
struct DeviceFns {
#define X(name) PFN_vk##name name = nullptr;
    PPT_DEVICE_FUNCS(X)
#undef X
};

struct InstanceWrapper {
    VkInstance handle;
    // Forward function lookups to the next layer.
    PFN_vkGetInstanceProcAddr getProcAddr;
    InstanceFns next;
    InstanceWrapper(VkInstance vkHandle, PFN_vkGetInstanceProcAddr vkGetProcAddr, const InstanceFns& vkNext)
        : handle(vkHandle), getProcAddr(vkGetProcAddr), next(vkNext) {}
};

struct DrawRecord {
    bool indexed;
    VkPrimitiveTopology topology;
    uint32_t count;
    uint32_t instances;
    VkPipeline pipeline;
    VkBuffer indexBuffer;
    VkDeviceSize indexOffset;
    std::optional<uint32_t> firstIndex;
    std::optional<uint64_t> primitives;
};

struct CommandBufferWrapper {
    struct Recording {
        InputAssembly assembly;
        VkPrimitiveTopology dynamicTopology = VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
        VkPipeline pipeline = VK_NULL_HANDLE;
        VkBuffer indexBuffer = VK_NULL_HANDLE;
        VkDeviceSize indexOffset = 0;
        bool captured = false;
        bool submitted = false;
        uint64_t submitSerial = 0;
        std::vector<DrawRecord> draws;
        bool drawsComplete = true;

        void clear() {
            assembly = {};
            dynamicTopology = VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
            pipeline = VK_NULL_HANDLE;
            indexBuffer = VK_NULL_HANDLE;
            indexOffset = 0;
            captured = false;
            submitted = false;
            submitSerial = 0;
            draws.clear();
            drawsComplete = true;
        }
    };

    VkCommandPool pool;
    Recording recording;

    explicit CommandBufferWrapper(VkCommandPool vkPool) : pool(vkPool) {}
};

struct CapturedBuffer {
    VkCommandBuffer buffer;
    uint64_t submitSerial;
    std::vector<DrawRecord> draws;
    bool complete;
};

struct DeviceWrapper {
    // Forward function lookups to the next layer.
    PFN_vkGetDeviceProcAddr getProcAddr;
    DeviceFns next;
    // Key by the full handle: command buffers share the device's dispatch table.
    std::unordered_map<VkCommandBuffer, std::unique_ptr<CommandBufferWrapper>> commandBuffers;
    std::unordered_map<VkPipeline, InputAssembly> pipelines;
    uint64_t frame = 0;
    bool capturing = false;
    uint64_t captureFrame = 0;
    bool triggerSeen = false;
    std::string lastTrigger;
    uint64_t submitSerial = 0;
    std::vector<CapturedBuffer> capturedBuffers;
    DeviceWrapper(PFN_vkGetDeviceProcAddr vkGetProcAddr, const DeviceFns& vkNext)
        : getProcAddr(vkGetProcAddr), next(vkNext) {}
};

// A physical device shares its instance's dispatch table. Key by that table so
// vkCreateDevice can find the next instance entry point from a physical device.
template <typename Handle> void* dispatchKey(Handle handle) {
    return *reinterpret_cast<void**>(handle);
}

extern std::mutex stateMutex;
DeviceWrapper* findDevice(void* key);
void keepCapturedDraws(DeviceWrapper* device, VkCommandBuffer buffer, CommandBufferWrapper::Recording& recording);
void writeCsv(std::vector<CapturedBuffer>& buffers, uint64_t frame);

}
