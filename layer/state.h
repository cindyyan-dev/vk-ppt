#pragma once

#include "primitives.h"
#include <vulkan/vulkan.h>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ppt {

// Filled once when the instance or device is created,
// not looked up by name on every call.
#define PPT_INSTANCE_FUNCS(X) X(DestroyInstance) X(EnumerateDeviceExtensionProperties) \
    X(GetPhysicalDeviceFeatures) X(GetPhysicalDeviceQueueFamilyProperties) X(GetPhysicalDeviceMemoryProperties) \
    X(GetPhysicalDeviceToolProperties) X(GetPhysicalDeviceToolPropertiesEXT)
#define PPT_DEVICE_FUNCS(X) \
    X(DestroyDevice) X(AllocateCommandBuffers) X(FreeCommandBuffers) X(DestroyCommandPool) \
    X(BeginCommandBuffer) X(ResetCommandBuffer) X(ResetCommandPool) \
    X(CreateGraphicsPipelines) X(DestroyPipeline) X(CmdBindPipeline) X(CmdDraw) X(CmdDrawIndexed) \
    X(CmdDrawIndirect) X(CmdDrawIndexedIndirect) X(CreateBuffer) X(DestroyBuffer) \
    X(GetBufferMemoryRequirements) X(AllocateMemory) X(FreeMemory) X(BindBufferMemory) X(MapMemory) \
    X(CmdCopyBuffer) X(CmdPipelineBarrier) \
    X(CmdSetPrimitiveTopology) X(CmdSetPrimitiveTopologyEXT) X(CmdBindShadersEXT) \
    X(CmdBindIndexBuffer) X(CmdBindIndexBuffer2) X(CmdBindIndexBuffer2KHR) \
    X(QueueSubmit) X(QueueSubmit2) X(QueueSubmit2KHR) X(QueuePresentKHR) \
    X(CreateRenderPass) X(CreateRenderPass2) X(CreateRenderPass2KHR) X(DestroyRenderPass) \
    X(CmdBeginRenderPass) X(CmdBeginRenderPass2) X(CmdBeginRenderPass2KHR) \
    X(CmdNextSubpass) X(CmdNextSubpass2) X(CmdNextSubpass2KHR) \
    X(CmdEndRenderPass) X(CmdEndRenderPass2) X(CmdEndRenderPass2KHR) \
    X(CreateCommandPool) X(DeviceWaitIdle) X(CreateQueryPool) X(DestroyQueryPool) X(GetQueryPoolResults) \
    X(CmdResetQueryPool) X(CmdBeginQuery) X(CmdEndQuery) X(CmdBeginQueryIndexedEXT) X(CmdEndQueryIndexedEXT) \
    X(CmdBeginDebugUtilsLabelEXT) X(CmdEndDebugUtilsLabelEXT) \
    X(CmdDebugMarkerBeginEXT) X(CmdDebugMarkerEndEXT) X(CmdDebugMarkerInsertEXT) \
    X(DebugMarkerSetObjectNameEXT) X(DebugMarkerSetObjectTagEXT)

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
    bool debugUtilsEnabled = false;
    bool nextHasDebugUtils = false;
    struct Messenger {
        VkDebugUtilsMessengerEXT handle;
        VkDebugUtilsMessageSeverityFlagsEXT severities;
        VkDebugUtilsMessageTypeFlagsEXT types;
        PFN_vkDebugUtilsMessengerCallbackEXT callback;
        void* userData;
    };
    std::vector<Messenger> messengers;
    uint64_t lastMessenger = 0;
    InstanceWrapper(VkInstance vkHandle, PFN_vkGetInstanceProcAddr vkGetProcAddr, const InstanceFns& vkNext)
        : handle(vkHandle), getProcAddr(vkGetProcAddr), next(vkNext) {}
};

struct SubpassInfo {
    uint32_t colors = 0;
    bool depth = false;
    std::optional<uint32_t> samples;
};

struct DrawRecord {
    bool indexed = false;
    bool indirect = false;
    VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
    bool mayRestart = false;
    std::optional<uint32_t> count;
    std::optional<uint32_t> instances;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkBuffer indexBuffer = VK_NULL_HANDLE;
    VkDeviceSize indexOffset = 0;
    std::optional<uint32_t> firstIndex;
    uint32_t drawCount = 1;
    std::optional<uint64_t> primitives;
    std::optional<uint32_t> querySlot;
    std::optional<uint64_t> visibleSamples;
    std::optional<uint32_t> argsSlot;
    std::optional<uint64_t> pass;
    std::optional<uint32_t> subpass;
    std::optional<SubpassInfo> subpassInfo;
    std::optional<VkExtent2D> extent;
    std::string label;
    std::string labelPath;
    std::string localLabel;
    std::string localPath;
    uint32_t labelPops = 0;
    uint32_t labelDepth = 0;
};

struct VkQueryPoolDeleter {
    PFN_vkDestroyQueryPool pfn;
    VkDevice device;
    void operator()(VkQueryPool pool) const {
        pfn(device, pool, nullptr);
    }
};
using UniqueVkQueryPool = std::unique_ptr<VkQueryPool_T, VkQueryPoolDeleter>;

struct VkBufferDeleter {
    PFN_vkDestroyBuffer pfn;
    VkDevice device;
    void operator()(VkBuffer buffer) const {
        pfn(device, buffer, nullptr);
    }
};
struct VkDeviceMemoryDeleter {
    PFN_vkFreeMemory pfn;
    VkDevice device;
    void operator()(VkDeviceMemory memory) const {
        pfn(device, memory, nullptr);
    }
};

constexpr VkDeviceSize kArgsSize = 2 * sizeof(uint32_t);

struct ArgsBuffer {
    std::unique_ptr<VkDeviceMemory_T, VkDeviceMemoryDeleter> memory;
    std::unique_ptr<VkBuffer_T, VkBufferDeleter> buffer;
    const uint32_t* mapped = nullptr;
};

struct ArgsCopy {
    VkBuffer source;
    VkDeviceSize offset;
    VkBuffer destination;
    uint32_t slot;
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
        bool inRenderPass = false;
        bool inSingleViewPass = false;
        VkRenderPass renderPass = VK_NULL_HANDLE;
        std::optional<uint64_t> pass;
        uint32_t subpass = 0;
        std::optional<SubpassInfo> subpassInfo;
        std::optional<VkExtent2D> extent;
        bool appOcclusionActive = false;
        VkQueryPool queryPool = VK_NULL_HANDLE;
        uint32_t queryCapacity = 0;
        uint32_t queriesUsed = 0;
        bool readsIndirectArgs = false;
        std::vector<ArgsCopy> argsCopies;
        std::vector<std::string> labels;
        uint32_t labelPops = 0;
        bool labelsLost = false;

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
            inRenderPass = false;
            inSingleViewPass = false;
            renderPass = VK_NULL_HANDLE;
            pass.reset();
            subpass = 0;
            subpassInfo.reset();
            extent.reset();
            appOcclusionActive = false;
            queryPool = VK_NULL_HANDLE;
            queryCapacity = 0;
            queriesUsed = 0;
            readsIndirectArgs = false;
            argsCopies.clear();
            labels.clear();
            labelPops = 0;
            labelsLost = false;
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
    VkQueryPool queryPool;
    uint32_t queriesUsed;
};

struct DeviceWrapper {
    VkDevice handle;
    // Forward function lookups to the next layer.
    PFN_vkGetDeviceProcAddr getProcAddr;
    DeviceFns next;
    // Key by the full handle: command buffers share the device's dispatch table.
    std::unordered_map<VkCommandBuffer, std::unique_ptr<CommandBufferWrapper>> commandBuffers;
    std::unordered_map<VkPipeline, InputAssembly> pipelines;
    // Render passes created without multiview. A query inside a multiview
    // subpass takes one slot per view, so draws are measured only inside
    // instances of these render passes.
    std::unordered_set<VkRenderPass> singleViewRenderPasses;
    std::unordered_map<VkRenderPass, std::vector<SubpassInfo>> renderPassSubpasses;
    uint64_t passSerial = 0;
    bool occlusionQueryPrecise = false;
    uint64_t frame = 0;
    bool capturing = false;
    uint64_t captureFrame = 0;
    bool triggerSeen = false;
    std::string lastTrigger;
    uint64_t submitSerial = 0;
    std::vector<CapturedBuffer> capturedBuffers;
    std::vector<UniqueVkQueryPool> layerQueryPools;
    uint32_t queryCapacity = 1024;
    bool queriesRanOut = false;
    std::unordered_set<VkQueryPool> appNonOcclusionPools;
    std::vector<VkQueueFamilyProperties> queueFamilies;
    std::unordered_set<VkCommandPool> measurableCommandPools;
    VkPhysicalDeviceMemoryProperties memoryProperties{};
    std::unordered_set<VkBuffer> readableIndirectBuffers;
    std::vector<ArgsBuffer> layerArgsBuffers;
    VkBuffer argsBuffer = VK_NULL_HANDLE;
    const uint32_t* argsMapped = nullptr;
    uint32_t argsCapacity = 1024;
    uint32_t argsUsed = 0;
    bool argsRanOut = false;
    bool debugUtilsEnabled = false;
    bool nextHasDebugUtils = false;
    bool debugMarkerEnabled = false;
    bool nextHasDebugMarker = false;
    std::unordered_map<VkQueue, std::vector<std::string>> queueLabels;
    DeviceWrapper(VkDevice vkHandle, PFN_vkGetDeviceProcAddr vkGetProcAddr, const DeviceFns& vkNext)
        : handle(vkHandle), getProcAddr(vkGetProcAddr), next(vkNext) {}
};

// A physical device shares its instance's dispatch table. Key by that table so
// vkCreateDevice can find the next instance entry point from a physical device.
template <typename Handle> void* dispatchKey(Handle handle) {
    return *reinterpret_cast<void**>(handle);
}

extern std::mutex stateMutex;
DeviceWrapper* findDevice(void* key);
void keepCapturedDraws(DeviceWrapper* device, VkCommandBuffer buffer, CommandBufferWrapper::Recording& recording);
std::string joinLabels(const std::vector<std::string>& labels, size_t count);
void applyLabels(DeviceWrapper* device, VkQueue queue, CommandBufferWrapper::Recording& recording);
void recordArgsCopies(DeviceWrapper* device, VkCommandBuffer buffer, const std::vector<ArgsCopy>& copies);
void writeCsv(std::vector<CapturedBuffer>& buffers, uint64_t frame);

}
