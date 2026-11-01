// Android loads the exported functions directly from the shared library. The loader's
// create-info links supply the next layer's entry points; commands this layer does not
// hook go straight to them.
#include "hooks.h"
#include "platform.h"
#include "state.h"
#include <vulkan/vk_layer.h>
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include <new>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace ppt;

std::mutex ppt::stateMutex;

namespace {
constexpr const char* kLayerName = "VK_LAYER_PPT_perdraw";
constexpr const char* kLayerDescription = "Per-draw primitive counts and visible samples";
const VkExtensionProperties kInstanceExtensions[] = {{VK_EXT_DEBUG_UTILS_EXTENSION_NAME, VK_EXT_DEBUG_UTILS_SPEC_VERSION}};
const VkExtensionProperties kDeviceExtensions[] = {
    {VK_EXT_TOOLING_INFO_EXTENSION_NAME, VK_EXT_TOOLING_INFO_SPEC_VERSION},
    {VK_EXT_DEBUG_MARKER_EXTENSION_NAME, VK_EXT_DEBUG_MARKER_SPEC_VERSION},
};

std::unordered_map<void*, std::unique_ptr<InstanceWrapper>> instances;
std::unordered_map<void*, std::unique_ptr<DeviceWrapper>> devices;

template <typename Handle> InstanceWrapper* findInstance(Handle instance) {
    std::lock_guard<std::mutex> guard(stateMutex);
    auto it = instances.find(dispatchKey(instance));
    return it == instances.end() ? nullptr : it->second.get();
}
template <typename Info> Info* findLink(const void* next, VkStructureType type) {
    auto* node = reinterpret_cast<Info*>(const_cast<void*>(next));
    while (node) {
        if (node->sType == type && node->function == VK_LAYER_LINK_INFO) {
            return node;
        }
        node = reinterpret_cast<Info*>(const_cast<void*>(node->pNext));
    }
    return nullptr;
}

size_t chainSize(VkStructureType type) {
    switch (type) {
    case VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO: return sizeof(VkLayerInstanceCreateInfo);
    case VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO: return sizeof(VkLayerDeviceCreateInfo);
#include "chain_sizes.inc"
    default: return 0;
    }
}

// Owns copies of the known nodes at the front of a pNext chain. The first
// unknown node and everything after it stay borrowed, as does whatever the
// copies point to.
struct ChainClone {
    std::vector<std::unique_ptr<std::byte[]>> storage;
    void* head = nullptr;
    const VkBaseInStructure* rest = nullptr;

    void clone(const void* chain, VkStructureType skip = VK_STRUCTURE_TYPE_MAX_ENUM) {
        storage.clear();
        head = nullptr;
        rest = reinterpret_cast<const VkBaseInStructure*>(chain);
        VkBaseOutStructure* previous = nullptr;
        for (; rest; rest = rest->pNext) {
            if (rest->sType == skip) {
                continue;
            }
            size_t size = chainSize(rest->sType);
            if (!size) {
                break;
            }
            std::unique_ptr<std::byte[]> allocation(new std::byte[size]);
            std::memcpy(allocation.get(), rest, size);
            auto* copy = reinterpret_cast<VkBaseOutStructure*>(allocation.get());
            storage.push_back(std::move(allocation));
            if (previous) {
                previous->pNext = copy;
            } else {
                head = copy;
            }
            previous = copy;
        }
        auto* borrowed = const_cast<VkBaseInStructure*>(rest);
        if (previous) {
            previous->pNext = reinterpret_cast<VkBaseOutStructure*>(borrowed);
        } else {
            head = borrowed;
        }
    }

    void* find(VkStructureType type) const {
        for (const auto& allocation : storage) {
            auto* node = reinterpret_cast<VkBaseOutStructure*>(allocation.get());
            if (node->sType == type) {
                return node;
            }
        }
        return nullptr;
    }

    const void* findUncopied(VkStructureType type) const {
        for (auto* node = rest; node; node = node->pNext) {
            if (node->sType == type) {
                return node;
            }
        }
        return nullptr;
    }
};

bool enablePreciseOcclusion(VkDeviceCreateInfo& info, const ChainClone& chain,
        VkPhysicalDeviceFeatures& features, bool supported) {
    // A Features2 we could not copy must not be modified, and pEnabledFeatures
    // must not be added next to it: leave the application's request as is.
    if (auto* borrowed = static_cast<const VkPhysicalDeviceFeatures2*>(
            chain.findUncopied(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2))) {
        return borrowed->features.occlusionQueryPrecise;
    }
    auto* features2 = static_cast<VkPhysicalDeviceFeatures2*>(
        chain.find(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2));
    if (!features2) {
        if (info.pEnabledFeatures) {
            features = *info.pEnabledFeatures;
        }
        info.pEnabledFeatures = &features;
    }
    auto& requested = features2 ? features2->features : features;
    // Only ever add the feature; never clear what the application asked for.
    if (supported) {
        requested.occlusionQueryPrecise = VK_TRUE;
    }
    return requested.occlusionQueryPrecise;
}

bool hasExtension(const std::vector<VkExtensionProperties>& extensions, const char* name) {
    for (const auto& extension : extensions) {
        if (!std::strcmp(extension.extensionName, name)) {
            return true;
        }
    }
    return false;
}

template <typename List> VkResult listExtensions(List list, std::vector<VkExtensionProperties>& extensions) {
    VkResult result;
    do {
        uint32_t count = 0;
        result = list(&count, nullptr);
        if (result != VK_SUCCESS) {
            break;
        }
        extensions.resize(count);
        result = list(&count, extensions.data());
        extensions.resize(count);
    } while (result == VK_INCOMPLETE);
    if (result != VK_SUCCESS) {
        extensions.clear();
    }
    return result;
}

template <typename T> VkResult fillArray(const T* items, uint32_t size, uint32_t* count, T* out) {
    if (!out) {
        *count = size;
        return VK_SUCCESS;
    }
    uint32_t copied = std::min(*count, size);
    std::copy_n(items, copied, out);
    *count = copied;
    return copied < size ? VK_INCOMPLETE : VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL createInstance(const VkInstanceCreateInfo* info,
        const VkAllocationCallbacks* allocator, VkInstance* instance) {
    auto* link = findLink<VkLayerInstanceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO);
    if (!link || !link->u.pLayerInfo) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    auto getProcAddr = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    auto create = reinterpret_cast<PFN_vkCreateInstance>(getProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
    if (!create) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    bool debugUtilsEnabled = std::any_of(info->ppEnabledExtensionNames, info->ppEnabledExtensionNames + info->enabledExtensionCount,
        [](const char* name) { return !std::strcmp(name, VK_EXT_DEBUG_UTILS_EXTENSION_NAME); });
    bool nextHasDebugUtils = false;
    VkResult result;
    try {
        auto enumerate = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
            getProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
        if (debugUtilsEnabled && enumerate) {
            std::vector<VkExtensionProperties> available;
            VkResult listed = listExtensions([&](uint32_t* count, VkExtensionProperties* properties) {
                return enumerate(nullptr, count, properties);
            }, available);
            if (listed != VK_SUCCESS && listed != VK_ERROR_LAYER_NOT_PRESENT) {
                return listed;
            }
            nextHasDebugUtils = hasExtension(available, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        }
        VkInstanceCreateInfo createInfo = *info;
        std::vector<const char*> extensions;
        ChainClone chain;
        if (debugUtilsEnabled && !nextHasDebugUtils) {
            for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
                const char* name = info->ppEnabledExtensionNames[i];
                if (std::strcmp(name, VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) {
                    extensions.push_back(name);
                }
            }
            createInfo.enabledExtensionCount = uint32_t(extensions.size());
            createInfo.ppEnabledExtensionNames = extensions.data();
            chain.clone(info->pNext, VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT);
            createInfo.pNext = chain.head;
        }
        result = create(&createInfo, allocator, instance);
    } catch (const std::bad_alloc&) {
        *instance = VK_NULL_HANDLE;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    if (result != VK_SUCCESS) {
        return result;
    }
    InstanceFns next;
#define X(name) next.name = reinterpret_cast<PFN_vk##name>(getProcAddr(*instance, "vk" #name));
    PPT_INSTANCE_FUNCS(X)
#undef X
    try {
        auto record = std::make_unique<InstanceWrapper>(*instance, getProcAddr, next);
        record->debugUtilsEnabled = debugUtilsEnabled;
        record->nextHasDebugUtils = nextHasDebugUtils;
        std::lock_guard<std::mutex> guard(stateMutex);
        instances.emplace(dispatchKey(*instance), std::move(record));
    } catch (const std::bad_alloc&) {
        next.DestroyInstance(*instance, allocator);
        *instance = VK_NULL_HANDLE;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL destroyInstance(VkInstance instance, const VkAllocationCallbacks* allocator) {
    if (!instance) {
        return;
    }
    std::unique_ptr<InstanceWrapper> record;
    {
        std::lock_guard<std::mutex> guard(stateMutex);
        auto it = instances.find(dispatchKey(instance));
        if (it == instances.end()) {
            return;
        }
        record = std::move(it->second);
        instances.erase(it);
    }
    record->next.DestroyInstance(instance, allocator);
}

VKAPI_ATTR VkResult VKAPI_CALL createDevice(VkPhysicalDevice physicalDevice,
        const VkDeviceCreateInfo* info, const VkAllocationCallbacks* allocator, VkDevice* device) {
    auto* link = findLink<VkLayerDeviceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
    if (!link || !link->u.pLayerInfo) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    auto getInstanceProcAddr = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    auto getDeviceProcAddr = link->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    auto* parent = findInstance(physicalDevice);
    if (!parent) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    auto create = reinterpret_cast<PFN_vkCreateDevice>(getInstanceProcAddr(parent->handle, "vkCreateDevice"));
    if (!create) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    auto getFeatures = parent->next.GetPhysicalDeviceFeatures;
    if (!getFeatures) {
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    VkPhysicalDeviceFeatures supported{};
    getFeatures(physicalDevice, &supported);
    for (auto* node = reinterpret_cast<const VkBaseInStructure*>(info->pNext); node; node = node->pNext) {
        if (node->sType != VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO) {
            continue;
        }
        auto* group = reinterpret_cast<const VkDeviceGroupDeviceCreateInfo*>(node);
        for (uint32_t i = 0; i < group->physicalDeviceCount; ++i) {
            VkPhysicalDeviceFeatures member{};
            getFeatures(group->pPhysicalDevices[i], &member);
            supported.occlusionQueryPrecise &= member.occlusionQueryPrecise;
        }
    }
    VkResult result;
    bool occlusionQueryPrecise;
    bool debugMarker = false;
    bool nextHasDebugMarker = false;
    try {
        VkDeviceCreateInfo createInfo = *info;
        std::vector<VkExtensionProperties> available;
        if (auto enumerate = parent->next.EnumerateDeviceExtensionProperties) {
            VkResult listed = listExtensions([&](uint32_t* count, VkExtensionProperties* properties) {
                return enumerate(physicalDevice, nullptr, count, properties);
            }, available);
            if (listed != VK_SUCCESS && listed != VK_ERROR_LAYER_NOT_PRESENT) {
                return listed;
            }
        }
        std::vector<const char*> extensions;
        for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
            const char* name = info->ppEnabledExtensionNames[i];
            if (!std::strcmp(name, VK_EXT_DEBUG_MARKER_EXTENSION_NAME)) {
                debugMarker = true;
            }
            bool ours = std::any_of(std::begin(kDeviceExtensions), std::end(kDeviceExtensions),
                [name](const VkExtensionProperties& extension) { return !std::strcmp(extension.extensionName, name); });
            if (!ours || hasExtension(available, name)) {
                extensions.push_back(name);
            }
        }
        createInfo.enabledExtensionCount = uint32_t(extensions.size());
        createInfo.ppEnabledExtensionNames = extensions.data();
        nextHasDebugMarker = debugMarker && hasExtension(available, VK_EXT_DEBUG_MARKER_EXTENSION_NAME);
        VkPhysicalDeviceFeatures features{};
        ChainClone chain;
        chain.clone(info->pNext);
        createInfo.pNext = chain.head;
        occlusionQueryPrecise = enablePreciseOcclusion(createInfo, chain, features, supported.occlusionQueryPrecise);
        // Advance the loader's cursor and its copy, if the link node was copied.
        auto* preparedLink = findLink<VkLayerDeviceCreateInfo>(createInfo.pNext,
            VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
        auto* nextLink = link->u.pLayerInfo->pNext;
        link->u.pLayerInfo = nextLink;
        preparedLink->u.pLayerInfo = nextLink;
        result = create(physicalDevice, &createInfo, allocator, device);
    } catch (const std::bad_alloc&) {
        *device = VK_NULL_HANDLE;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    if (result != VK_SUCCESS) {
        return result;
    }
    DeviceFns next;
#define X(name) next.name = reinterpret_cast<PFN_vk##name>(getDeviceProcAddr(*device, "vk" #name));
    PPT_DEVICE_FUNCS(X)
#undef X
    try {
        auto record = std::make_unique<DeviceWrapper>(*device, getDeviceProcAddr, next);
        record->occlusionQueryPrecise = occlusionQueryPrecise;
        record->debugUtilsEnabled = parent->debugUtilsEnabled;
        record->nextHasDebugUtils = parent->nextHasDebugUtils;
        record->debugMarkerEnabled = debugMarker;
        record->nextHasDebugMarker = nextHasDebugMarker;
        auto getFamilies = parent->next.GetPhysicalDeviceQueueFamilyProperties;
        if (getFamilies) {
            uint32_t count = 0;
            getFamilies(physicalDevice, &count, nullptr);
            record->queueFamilies.resize(count);
            getFamilies(physicalDevice, &count, record->queueFamilies.data());
            record->queueFamilies.resize(count);
        }
        if (auto getMemory = parent->next.GetPhysicalDeviceMemoryProperties) {
            getMemory(physicalDevice, &record->memoryProperties);
        }
        std::lock_guard<std::mutex> guard(stateMutex);
        devices.emplace(dispatchKey(*device), std::move(record));
    } catch (const std::bad_alloc&) {
        next.DestroyDevice(*device, allocator);
        *device = VK_NULL_HANDLE;
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL destroyDevice(VkDevice device, const VkAllocationCallbacks* allocator) {
    if (!device) {
        return;
    }
    std::unique_ptr<DeviceWrapper> record;
    {
        std::lock_guard<std::mutex> guard(stateMutex);
        auto it = devices.find(dispatchKey(device));
        if (it == devices.end()) {
            return;
        }
        record = std::move(it->second);
        devices.erase(it);
    }
    // Before DestroyDevice: the pools are children of the device.
    record->layerQueryPools.clear();
    record->layerArgsBuffers.clear();
    record->next.DestroyDevice(device, allocator);
}

VkResult enumerateLayer(uint32_t* count, VkLayerProperties* properties) {
    if (!properties) {
        *count = 1;
        return VK_SUCCESS;
    }
    if (*count == 0) {
        return VK_INCOMPLETE;
    }
    VkLayerProperties layer{};
    std::strcpy(layer.layerName, kLayerName);
    layer.specVersion = VK_API_VERSION_1_1;
    layer.implementationVersion = 1;
    std::strcpy(layer.description, kLayerDescription);
    *properties = layer;
    *count = 1;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL getPhysicalDeviceToolProperties(VkPhysicalDevice physicalDevice,
        uint32_t* count, VkPhysicalDeviceToolProperties* tools) {
    auto* record = findInstance(physicalDevice);
    if (!record) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    auto next = record->next.GetPhysicalDeviceToolProperties;
    if (!next) {
        next = record->next.GetPhysicalDeviceToolPropertiesEXT;
    }
    if (tools && *count == 0) {
        return VK_INCOMPLETE;
    }
    uint32_t below = tools ? *count - 1 : 0;
    VkResult result = VK_SUCCESS;
    if (next) {
        result = next(physicalDevice, &below, tools ? tools + 1 : nullptr);
    } else {
        below = 0;
    }
    if (result < 0) {
        return result;
    }
    if (tools) {
        std::strcpy(tools->name, "vk-ppt");
        std::strcpy(tools->version, "1");
        // UE turns on its draw labels only for a tool with both DEBUG_MARKERS and TRACING.
        tools->purposes = VK_TOOL_PURPOSE_PROFILING_BIT | VK_TOOL_PURPOSE_TRACING_BIT |
            VK_TOOL_PURPOSE_DEBUG_MARKERS_BIT_EXT;
        std::strcpy(tools->description, kLayerDescription);
        std::strcpy(tools->layer, kLayerName);
    }
    *count = below + 1;
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL createDebugUtilsMessengerEXT(VkInstance instance, const VkDebugUtilsMessengerCreateInfoEXT* info,
        const VkAllocationCallbacks*, VkDebugUtilsMessengerEXT* messenger) {
    auto* record = findInstance(instance);
    if (!record) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    std::lock_guard<std::mutex> guard(stateMutex);
    auto handle = reinterpret_cast<VkDebugUtilsMessengerEXT>(uintptr_t(++record->lastMessenger));
    try {
        record->messengers.push_back({handle, info->messageSeverity, info->messageType, info->pfnUserCallback, info->pUserData});
    } catch (const std::bad_alloc&) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    *messenger = handle;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL destroyDebugUtilsMessengerEXT(VkInstance instance, VkDebugUtilsMessengerEXT messenger,
        const VkAllocationCallbacks*) {
    auto* record = findInstance(instance);
    if (!record) {
        return;
    }
    std::lock_guard<std::mutex> guard(stateMutex);
    auto& messengers = record->messengers;
    messengers.erase(std::remove_if(messengers.begin(), messengers.end(),
        [messenger](const InstanceWrapper::Messenger& entry) { return entry.handle == messenger; }), messengers.end());
}
VKAPI_ATTR void VKAPI_CALL submitDebugUtilsMessageEXT(VkInstance instance, VkDebugUtilsMessageSeverityFlagBitsEXT severity,
        VkDebugUtilsMessageTypeFlagsEXT types, const VkDebugUtilsMessengerCallbackDataEXT* data) {
    auto* record = findInstance(instance);
    if (!record) {
        return;
    }
    std::vector<InstanceWrapper::Messenger> matching;
    {
        std::lock_guard<std::mutex> guard(stateMutex);
        try {
            for (const auto& entry : record->messengers) {
                if ((entry.severities & severity) && (entry.types & types)) {
                    matching.push_back(entry);
                }
            }
        } catch (const std::bad_alloc&) {
            platform::logError("dropped one debug message: out of memory");
            return;
        }
    }
    for (const auto& entry : matching) {
        entry.callback(severity, types, data, entry.userData);
    }
}
VKAPI_ATTR void VKAPI_CALL cmdInsertDebugUtilsLabelEXT(VkCommandBuffer, const VkDebugUtilsLabelEXT*) {}
VKAPI_ATTR void VKAPI_CALL queueBeginDebugUtilsLabelEXT(VkQueue, const VkDebugUtilsLabelEXT*) {}
VKAPI_ATTR void VKAPI_CALL queueEndDebugUtilsLabelEXT(VkQueue) {}
VKAPI_ATTR void VKAPI_CALL queueInsertDebugUtilsLabelEXT(VkQueue, const VkDebugUtilsLabelEXT*) {}
VKAPI_ATTR VkResult VKAPI_CALL setDebugUtilsObjectNameEXT(VkDevice, const VkDebugUtilsObjectNameInfoEXT*) {
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL setDebugUtilsObjectTagEXT(VkDevice, const VkDebugUtilsObjectTagInfoEXT*) {
    return VK_SUCCESS;
}

PFN_vkVoidFunction debugUtilsProcAddr(const char* name, bool nextHasDebugUtils) {
    static const struct {
        const char* name;
        PFN_vkVoidFunction hook;
    } labels[] = {
        {"vkCmdBeginDebugUtilsLabelEXT", reinterpret_cast<PFN_vkVoidFunction>(cmdBeginDebugUtilsLabelEXT)},
        {"vkCmdEndDebugUtilsLabelEXT", reinterpret_cast<PFN_vkVoidFunction>(cmdEndDebugUtilsLabelEXT)},
    }, stubs[] = {
        {"vkCmdInsertDebugUtilsLabelEXT", reinterpret_cast<PFN_vkVoidFunction>(cmdInsertDebugUtilsLabelEXT)},
        {"vkQueueBeginDebugUtilsLabelEXT", reinterpret_cast<PFN_vkVoidFunction>(queueBeginDebugUtilsLabelEXT)},
        {"vkQueueEndDebugUtilsLabelEXT", reinterpret_cast<PFN_vkVoidFunction>(queueEndDebugUtilsLabelEXT)},
        {"vkQueueInsertDebugUtilsLabelEXT", reinterpret_cast<PFN_vkVoidFunction>(queueInsertDebugUtilsLabelEXT)},
        {"vkSetDebugUtilsObjectNameEXT", reinterpret_cast<PFN_vkVoidFunction>(setDebugUtilsObjectNameEXT)},
        {"vkSetDebugUtilsObjectTagEXT", reinterpret_cast<PFN_vkVoidFunction>(setDebugUtilsObjectTagEXT)},
    };
    for (const auto& entry : labels) {
        if (!std::strcmp(name, entry.name)) {
            return entry.hook;
        }
    }
    if (nextHasDebugUtils) {
        return nullptr;
    }
    for (const auto& entry : stubs) {
        if (!std::strcmp(name, entry.name)) {
            return entry.hook;
        }
    }
    return nullptr;
}

PFN_vkVoidFunction debugMarkerProcAddr(const char* name) {
    static const struct {
        const char* name;
        PFN_vkVoidFunction hook;
    } markers[] = {
        {"vkCmdDebugMarkerBeginEXT", reinterpret_cast<PFN_vkVoidFunction>(cmdDebugMarkerBeginEXT)},
        {"vkCmdDebugMarkerEndEXT", reinterpret_cast<PFN_vkVoidFunction>(cmdDebugMarkerEndEXT)},
        {"vkCmdDebugMarkerInsertEXT", reinterpret_cast<PFN_vkVoidFunction>(cmdDebugMarkerInsertEXT)},
        {"vkDebugMarkerSetObjectNameEXT", reinterpret_cast<PFN_vkVoidFunction>(debugMarkerSetObjectNameEXT)},
        {"vkDebugMarkerSetObjectTagEXT", reinterpret_cast<PFN_vkVoidFunction>(debugMarkerSetObjectTagEXT)},
    };
    for (const auto& entry : markers) {
        if (!std::strcmp(name, entry.name)) {
            return entry.hook;
        }
    }
    return nullptr;
}
} // namespace

ppt::DeviceWrapper* ppt::findDevice(void* key) {
    std::lock_guard<std::mutex> guard(stateMutex);
    auto it = devices.find(key);
    return it == devices.end() ? nullptr : it->second.get();
}

PPT_EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceLayerProperties(uint32_t* count, VkLayerProperties* properties) {
    return enumerateLayer(count, properties);
}
PPT_EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceLayerProperties(VkPhysicalDevice, uint32_t* count, VkLayerProperties* properties) {
    return enumerateLayer(count, properties);
}
PPT_EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceExtensionProperties(const char* name,
        uint32_t* count, VkExtensionProperties* properties) {
    if (!name || std::strcmp(name, kLayerName)) {
        return VK_ERROR_LAYER_NOT_PRESENT;
    }
    return fillArray(kInstanceExtensions, uint32_t(std::size(kInstanceExtensions)), count, properties);
}

PPT_EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceExtensionProperties(VkPhysicalDevice physicalDevice,
        const char* name, uint32_t* count, VkExtensionProperties* properties) {
    if (name) {
        if (std::strcmp(name, kLayerName)) {
            return VK_ERROR_LAYER_NOT_PRESENT;
        }
        return fillArray(kDeviceExtensions, uint32_t(std::size(kDeviceExtensions)), count, properties);
    }
    auto* record = findInstance(physicalDevice);
    if (!record) {
        return VK_ERROR_LAYER_NOT_PRESENT;
    }
    try {
        std::vector<VkExtensionProperties> extensions;
        VkResult result = listExtensions([&](uint32_t* nextCount, VkExtensionProperties* nextProperties) {
            return record->next.EnumerateDeviceExtensionProperties(physicalDevice, nullptr, nextCount, nextProperties);
        }, extensions);
        if (result != VK_SUCCESS) {
            return result;
        }
        for (const auto& extension : kDeviceExtensions) {
            if (!hasExtension(extensions, extension.extensionName)) {
                extensions.push_back(extension);
            }
        }
        return fillArray(extensions.data(), uint32_t(extensions.size()), count, properties);
    } catch (const std::bad_alloc&) {
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
}

static PFN_vkVoidFunction deviceProcAddr(const char* name, PFN_vkVoidFunction next) {
    if (!next) {
        return nullptr;
    }
    static const struct {
        const char* name;
        PFN_vkVoidFunction hook;
    } entries[] = {
        {"vkGetDeviceProcAddr", reinterpret_cast<PFN_vkVoidFunction>(vkGetDeviceProcAddr)},
        {"vkDestroyDevice", reinterpret_cast<PFN_vkVoidFunction>(destroyDevice)},
        {"vkAllocateCommandBuffers", reinterpret_cast<PFN_vkVoidFunction>(allocateCommandBuffers)},
        {"vkFreeCommandBuffers", reinterpret_cast<PFN_vkVoidFunction>(freeCommandBuffers)},
        {"vkDestroyCommandPool", reinterpret_cast<PFN_vkVoidFunction>(destroyCommandPool)},
        {"vkBeginCommandBuffer", reinterpret_cast<PFN_vkVoidFunction>(beginCommandBuffer)},
        {"vkResetCommandBuffer", reinterpret_cast<PFN_vkVoidFunction>(resetCommandBuffer)},
        {"vkResetCommandPool", reinterpret_cast<PFN_vkVoidFunction>(resetCommandPool)},
        {"vkCreateGraphicsPipelines", reinterpret_cast<PFN_vkVoidFunction>(createGraphicsPipelines)},
        {"vkDestroyPipeline", reinterpret_cast<PFN_vkVoidFunction>(destroyPipeline)},
        {"vkCmdBindPipeline", reinterpret_cast<PFN_vkVoidFunction>(cmdBindPipeline)},
        {"vkCmdDraw", reinterpret_cast<PFN_vkVoidFunction>(cmdDraw)},
        {"vkCmdDrawIndexed", reinterpret_cast<PFN_vkVoidFunction>(cmdDrawIndexed)},
        {"vkCmdDrawIndirect", reinterpret_cast<PFN_vkVoidFunction>(cmdDrawIndirect)},
        {"vkCmdDrawIndexedIndirect", reinterpret_cast<PFN_vkVoidFunction>(cmdDrawIndexedIndirect)},
        {"vkCreateBuffer", reinterpret_cast<PFN_vkVoidFunction>(createBuffer)},
        {"vkDestroyBuffer", reinterpret_cast<PFN_vkVoidFunction>(destroyBuffer)},
        {"vkCmdSetPrimitiveTopology", reinterpret_cast<PFN_vkVoidFunction>(cmdSetPrimitiveTopology)},
        {"vkCmdSetPrimitiveTopologyEXT", reinterpret_cast<PFN_vkVoidFunction>(cmdSetPrimitiveTopologyEXT)},
        {"vkCmdBindShadersEXT", reinterpret_cast<PFN_vkVoidFunction>(cmdBindShadersEXT)},
        {"vkCmdBindIndexBuffer", reinterpret_cast<PFN_vkVoidFunction>(cmdBindIndexBuffer)},
        {"vkCmdBindIndexBuffer2", reinterpret_cast<PFN_vkVoidFunction>(cmdBindIndexBuffer2)},
        {"vkCmdBindIndexBuffer2KHR", reinterpret_cast<PFN_vkVoidFunction>(cmdBindIndexBuffer2KHR)},
        {"vkQueueSubmit", reinterpret_cast<PFN_vkVoidFunction>(queueSubmit)},
        {"vkQueueSubmit2", reinterpret_cast<PFN_vkVoidFunction>(queueSubmit2)},
        {"vkQueueSubmit2KHR", reinterpret_cast<PFN_vkVoidFunction>(queueSubmit2KHR)},
        {"vkQueuePresentKHR", reinterpret_cast<PFN_vkVoidFunction>(queuePresentKHR)},
        {"vkCreateRenderPass", reinterpret_cast<PFN_vkVoidFunction>(createRenderPass)},
        {"vkCreateRenderPass2", reinterpret_cast<PFN_vkVoidFunction>(createRenderPass2)},
        {"vkCreateRenderPass2KHR", reinterpret_cast<PFN_vkVoidFunction>(createRenderPass2KHR)},
        {"vkDestroyRenderPass", reinterpret_cast<PFN_vkVoidFunction>(destroyRenderPass)},
        {"vkCmdBeginRenderPass", reinterpret_cast<PFN_vkVoidFunction>(cmdBeginRenderPass)},
        {"vkCmdBeginRenderPass2", reinterpret_cast<PFN_vkVoidFunction>(cmdBeginRenderPass2)},
        {"vkCmdBeginRenderPass2KHR", reinterpret_cast<PFN_vkVoidFunction>(cmdBeginRenderPass2KHR)},
        {"vkCmdNextSubpass", reinterpret_cast<PFN_vkVoidFunction>(cmdNextSubpass)},
        {"vkCmdNextSubpass2", reinterpret_cast<PFN_vkVoidFunction>(cmdNextSubpass2)},
        {"vkCmdNextSubpass2KHR", reinterpret_cast<PFN_vkVoidFunction>(cmdNextSubpass2KHR)},
        {"vkCmdEndRenderPass", reinterpret_cast<PFN_vkVoidFunction>(cmdEndRenderPass)},
        {"vkCmdEndRenderPass2", reinterpret_cast<PFN_vkVoidFunction>(cmdEndRenderPass2)},
        {"vkCmdEndRenderPass2KHR", reinterpret_cast<PFN_vkVoidFunction>(cmdEndRenderPass2KHR)},
        {"vkCreateCommandPool", reinterpret_cast<PFN_vkVoidFunction>(createCommandPool)},
        {"vkCreateQueryPool", reinterpret_cast<PFN_vkVoidFunction>(createQueryPool)},
        {"vkDestroyQueryPool", reinterpret_cast<PFN_vkVoidFunction>(destroyQueryPool)},
        {"vkCmdBeginQuery", reinterpret_cast<PFN_vkVoidFunction>(cmdBeginQuery)},
        {"vkCmdEndQuery", reinterpret_cast<PFN_vkVoidFunction>(cmdEndQuery)},
        {"vkCmdBeginQueryIndexedEXT", reinterpret_cast<PFN_vkVoidFunction>(cmdBeginQueryIndexedEXT)},
        {"vkCmdEndQueryIndexedEXT", reinterpret_cast<PFN_vkVoidFunction>(cmdEndQueryIndexedEXT)},
    };
    for (const auto& entry : entries) {
        if (!std::strcmp(name, entry.name)) {
            return entry.hook;
        }
    }
    return next;
}

PPT_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char* name) {
    if (!device || !name) {
        return nullptr;
    }
    auto* record = findDevice(dispatchKey(device));
    if (!record) {
        return nullptr;
    }
    if (record->debugUtilsEnabled) {
        if (auto hook = debugUtilsProcAddr(name, record->nextHasDebugUtils)) {
            return hook;
        }
    }
    if (record->debugMarkerEnabled) {
        if (auto hook = debugMarkerProcAddr(name)) {
            return hook;
        }
    }
    return deviceProcAddr(name, record->getProcAddr(device, name));
}

PPT_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char* name) {
    if (!name) {
        return nullptr;
    }
#define ENTRY(vkName, function) if (!std::strcmp(name, vkName)) return reinterpret_cast<PFN_vkVoidFunction>(function)
    ENTRY("vkCreateInstance", createInstance);
    ENTRY("vkGetInstanceProcAddr", vkGetInstanceProcAddr);
    ENTRY("vkEnumerateInstanceLayerProperties", vkEnumerateInstanceLayerProperties);
    ENTRY("vkEnumerateInstanceExtensionProperties", vkEnumerateInstanceExtensionProperties);
    if (!instance) {
        return nullptr;
    }
    ENTRY("vkCreateDevice", createDevice);
    ENTRY("vkDestroyInstance", destroyInstance);
    ENTRY("vkEnumerateDeviceLayerProperties", vkEnumerateDeviceLayerProperties);
    ENTRY("vkEnumerateDeviceExtensionProperties", vkEnumerateDeviceExtensionProperties);
    ENTRY("vkGetPhysicalDeviceToolPropertiesEXT", getPhysicalDeviceToolProperties);
    auto* record = findInstance(instance);
    if (!record) {
        return nullptr;
    }
    if (auto hook = debugMarkerProcAddr(name)) {
        return hook;
    }
    auto next = record->getProcAddr(instance, name);
    if (next) {
        ENTRY("vkGetPhysicalDeviceToolProperties", getPhysicalDeviceToolProperties);
    }
    if (record->debugUtilsEnabled) {
        if (auto hook = debugUtilsProcAddr(name, record->nextHasDebugUtils)) {
            return hook;
        }
        if (!record->nextHasDebugUtils) {
            ENTRY("vkCreateDebugUtilsMessengerEXT", createDebugUtilsMessengerEXT);
            ENTRY("vkDestroyDebugUtilsMessengerEXT", destroyDebugUtilsMessengerEXT);
            ENTRY("vkSubmitDebugUtilsMessageEXT", submitDebugUtilsMessageEXT);
        }
    }
#undef ENTRY
    return deviceProcAddr(name, next);
}
