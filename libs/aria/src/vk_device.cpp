module;
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define VK_USE_PLATFORM_WIN32_KHR
#include <volk.h>
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#include <vma/vk_mem_alloc.h>
module aria;
import std;
import hoshino;
import :vk_common;

namespace aria::vk {
VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                         VkDebugUtilsMessageTypeFlagsEXT type,
                                         const VkDebugUtilsMessengerCallbackDataEXT *data, void *user) noexcept {
    auto &s = *static_cast<device::state *>(user);
    if (!(type & (VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT))) {
        ++s.notices;
        return VK_FALSE;
    }
    const auto id = data ? static_cast<std::uint32_t>(data->messageIdNumber) : 0u;
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        ++s.errors;
        s.trace.on_trace({trace_kind::validation_error, id});
    } else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        ++s.warnings;
        s.trace.on_trace({trace_kind::validation_warning, id});
    } else
        return VK_FALSE;
    if (data && data->pMessage) {
        std::uint8_t empty = 0;
        if (s.noted.compare_exchange_strong(empty, 1, std::memory_order_acquire)) {
            std::strncpy(s.first.data(), data->pMessage, s.first.size() - 1);
            s.noted.store(2, std::memory_order_release);
        }
    }
    return VK_FALSE;
}

constexpr const char *validation_layer = "VK_LAYER_KHRONOS_validation";

bool has(std::span<const VkExtensionProperties> list, const char *name) noexcept {
    return std::ranges::any_of(list, [&](const auto &e) { return std::strcmp(e.extensionName, name) == 0; });
}

// Gathers the contract's inputs from a physical device. Startup only.
struct pnext_chain {
    void **tail;
    explicit pnext_chain(auto &head) noexcept : tail(&head.pNext) {}
    void operator()(auto &next) noexcept {
        *tail=&next;
        tail=&next.pNext;
    }
};
struct core_features {
    VkPhysicalDeviceFeatures2 base{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    VkPhysicalDeviceVulkan12Features v12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan13Features v13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan14Features v14{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES};

    explicit core_features(unsigned api) noexcept {
        if(api>=api_version(1,2)) base.pNext=&v12;
        if(api>=api_version(1,3)) v12.pNext=&v13;
        if(api>=api_version(1,4)) v13.pNext=&v14;
    }
    core_features(const core_features&)=delete;
    template<unsigned Minor> auto &version() noexcept {
        if constexpr(Minor==0) return base.features;
        else if constexpr(Minor==2) return v12;
        else if constexpr(Minor==3) return v13;
        else { static_assert(Minor==4); return v14; }
    }
    static consteval std::meta::info member(std::meta::info type,std::string_view name) {
        for(auto m:std::meta::nonstatic_data_members_of(type,std::meta::access_context::unprivileged()))
            if(std::meta::identifier_of(m)==name) return m;
        throw "unknown Vulkan core feature";
    }
    template<bool Enable> void transfer(capabilities &caps) noexcept {
        template for (constexpr auto field : std::meta::members_with<vk_feature>(^^capabilities)) {
            if constexpr (!Enable) caps.[:field:]=true;
            template for (constexpr auto tag : std::meta::annotations_of_with_type(field, ^^vk_feature)) {
                constexpr auto spec=std::meta::extract<vk_feature>(tag);
                auto &group=version<spec.minor>();
                using T=std::remove_reference_t<decltype(group)>;
                constexpr auto bit=member(^^T,spec.name);
                if constexpr (Enable) group.[:bit:]=caps.[:field:];
                else caps.[:field:] &= group.[:bit:]!=0;
            }
        }
    }
};

result<device_info> describe(VkPhysicalDevice pd) noexcept {
    device_info out{};
    auto &c = out.caps;
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    vkGetPhysicalDeviceProperties2(pd, &props);
    const auto &p = props.properties;
    std::strncpy(out.name.data(), p.deviceName, out.name.size() - 1);
    out.vendor = p.vendorID;
    out.id = p.deviceID;
    out.driver = p.driverVersion;
    c.api = p.apiVersion;
    c.discrete = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    c.max_push_bytes = p.limits.maxPushConstantsSize;
    c.color_samples=p.limits.framebufferColorSampleCounts;
    c.depth_samples=p.limits.framebufferDepthSampleCounts;

    core_features core{c.api};
    vkGetPhysicalDeviceFeatures2(pd,&core.base);
    core.transfer<false>(c);
    if(core.base.features.samplerAnisotropy) c.max_anisotropy=p.limits.maxSamplerAnisotropy;

    std::uint32_t families = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &families, nullptr);
    std::vector<VkQueueFamilyProperties> family(families);
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &families, family.data());
    c.graphics_queue = std::ranges::any_of(family, [](const auto &f) {
        return (f.queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) ==
               (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT);
    });

    std::uint32_t count = 0;
    checked::vkEnumerateDeviceExtensionProperties(pd, nullptr, &count, nullptr)
        ?? as(error::device, "vkEnumerateDeviceExtensionProperties");
    std::vector<VkExtensionProperties> extensions(count);
    checked::vkEnumerateDeviceExtensionProperties(pd, nullptr, &count, extensions.data())
        ?? as(error::device, "vkEnumerateDeviceExtensionProperties");
    extensions.resize(count);
    c.swapchain = has(extensions, "VK_KHR_swapchain");
    {
        VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR m1{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR};
        VkPhysicalDevicePresentIdFeaturesKHR id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR};
        VkPhysicalDevicePresentWaitFeaturesKHR wait{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR};
        VkPhysicalDeviceFeatures2 q{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        const bool m1_ext =
            has(extensions, "VK_KHR_swapchain_maintenance1") || has(extensions, "VK_EXT_swapchain_maintenance1");
        const bool id_ext = has(extensions, "VK_KHR_present_id"), wait_ext = has(extensions, "VK_KHR_present_wait");
        pnext_chain chain{q};
        if (m1_ext) chain(m1);
        if (id_ext) chain(id);
        if (wait_ext) chain(wait);
        vkGetPhysicalDeviceFeatures2(pd, &q);
        c.swapchain_maintenance1 = m1_ext && m1.swapchainMaintenance1;
        c.present_id = id_ext && id.presentId;
        c.present_wait = wait_ext && wait.presentWait;
    }

    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(pd, &memory);
    for (std::uint32_t i = 0; i < memory.memoryHeapCount; ++i)
        if (memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
            c.device_local_bytes = std::max<std::uint64_t>(c.device_local_bytes, memory.memoryHeaps[i].size);
    constexpr auto mappable = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    for (std::uint32_t i = 0; i < memory.memoryTypeCount; ++i)
        if ((memory.memoryTypes[i].propertyFlags & mappable) == mappable)
            c.mappable_vram_bytes = std::max<std::uint64_t>(c.mappable_vram_bytes,
                                                            memory.memoryHeaps[memory.memoryTypes[i].heapIndex].size);
    return out;
}

// Creates an instance, with validation and the debug messenger when asked. Startup only.
result<void> create_instance(device::state &s, bool validation, bool presentation = false) noexcept {
    checked::volkInitialize() ?? as(error::loader, "vulkan-1.dll");
    if (volkGetInstanceVersion() < api_version(1, 4))
        return fail(error::loader, 0, "Vulkan 1.4 loader");
    std::vector<const char *> layers, extensions;
    if (presentation) {
        std::uint32_t count = 0;
        checked::vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr)
            ?? as(error::instance, "vkEnumerateInstanceExtensionProperties");
        std::vector<VkExtensionProperties> available(count);
        checked::vkEnumerateInstanceExtensionProperties(nullptr, &count, available.data())
            ?? as(error::instance, "vkEnumerateInstanceExtensionProperties");
        available.resize(count);
        for (auto name : {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME})
            if (!has(available, name))
                return fail(error::instance, 0, name);
        extensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
        extensions.push_back(VK_KHR_WIN32_SURFACE_EXTENSION_NAME);
        // Surface maintenance1 lets the device enable swapchain maintenance1 of the same flavour.
        // Both flavours are enabled when offered; create_device picks the one the driver matches.
        if (has(available, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME)) {
            s.surface_maintenance_khr = has(available, VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
            s.surface_maintenance_ext = has(available, VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
            if (s.surface_maintenance_khr || s.surface_maintenance_ext)
                extensions.push_back(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
            if (s.surface_maintenance_khr)
                extensions.push_back(VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
            if (s.surface_maintenance_ext)
                extensions.push_back(VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
        }
        s.presentation = true;
    }
    if (validation) {
        std::uint32_t count = 0;
        checked::vkEnumerateInstanceLayerProperties(&count, nullptr)
            ?? as(error::instance, "vkEnumerateInstanceLayerProperties");
        std::vector<VkLayerProperties> available(count);
        checked::vkEnumerateInstanceLayerProperties(&count, available.data())
            ?? as(error::instance, "vkEnumerateInstanceLayerProperties");
        if (!std::ranges::any_of(available, [](const auto &l) { return std::strcmp(l.layerName, validation_layer) == 0; }))
            return fail(error::instance, 0, "VK_LAYER_KHRONOS_validation is not installed");
        layers.push_back(validation_layer);
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "aria";
    app.pEngineName = "aria";
    app.apiVersion = VK_API_VERSION_1_4;
    VkDebugUtilsMessengerCreateInfoEXT messenger{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    messenger.messageSeverity =
        VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                            VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    messenger.pfnUserCallback = on_message;
    messenger.pUserData = &s;
    const VkValidationFeatureEnableEXT enables[]{VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT};
    VkValidationFeaturesEXT features{VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT};
    features.enabledValidationFeatureCount = 1;
    features.pEnabledValidationFeatures = enables;
    features.pNext = &messenger;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    info.enabledLayerCount = std::uint32_t(layers.size());
    info.ppEnabledLayerNames = layers.data();
    info.enabledExtensionCount = std::uint32_t(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    if (validation)
        info.pNext = &features;
    checked::vkCreateInstance(&info, nullptr, &s.instance) ?? as(error::instance, "vkCreateInstance");
    volkLoadInstanceOnly(s.instance);
    if (validation)
        checked::vkCreateDebugUtilsMessengerEXT(s.instance, &messenger, nullptr, &s.messenger)
            ?? as(error::instance, "vkCreateDebugUtilsMessengerEXT");
    return {};
}

result<std::vector<VkPhysicalDevice>> physical_devices(VkInstance instance) noexcept {
    std::uint32_t count = 0;
    checked::vkEnumeratePhysicalDevices(instance, &count, nullptr)
        ?? as(error::instance, "vkEnumeratePhysicalDevices");
    std::vector<VkPhysicalDevice> list(count);
    checked::vkEnumeratePhysicalDevices(instance, &count, list.data())
        ?? as(error::instance, "vkEnumeratePhysicalDevices");
    list.resize(count);
    return list;
}

// The buffer and image usages each pool's memory type must serve.
constexpr VkBufferUsageFlags any_buffer = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                          VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                                          VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                                          VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
constexpr VkImageUsageFlags any_image = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                        VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_DST_BIT;
// One fixed block, reserved now and never grown. VMA 3's default pool algorithm is TLSF.
result<VmaPool> reserve_pool(VmaAllocator allocator, std::uint32_t type, std::uint64_t bytes) noexcept {
    VmaPoolCreateInfo info{};
    info.memoryTypeIndex = type;
    info.blockSize = bytes;
    info.minBlockCount = info.maxBlockCount = 1;
    VmaPool pool{};
    checked::vmaCreatePool(allocator, &info, &pool) ?? as(error::memory, "vmaCreatePool");
    return pool;
}
result<mapped_buffer> dedicated(VmaAllocator allocator, VkDevice device, std::uint64_t bytes, memory_use use,
                                VkBufferUsageFlags usage) noexcept {
    mapped_buffer out{};
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = bytes;
    info.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    auto memory = placement(use);
    memory.flags |= VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
    VmaAllocationInfo placed{};
    checked::vmaCreateBuffer(allocator, &info, &memory, &out.buffer, &out.allocation, &placed)
        ?? as(error::memory, use == memory_use::stream ? "ring" : "staging");
    out.data = static_cast<std::byte *>(placed.pMappedData);
    out.bytes = bytes;
    VkBufferDeviceAddressInfo address{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    address.buffer = out.buffer;
    out.address = vkGetBufferDeviceAddress(device, &address);
    return out;
}
}

namespace aria {
device::device(std::unique_ptr<state> p) noexcept : s(std::move(p)) {}
void testing::probe::arm(device &gpu, point p) noexcept { gpu.s->probe = {p}; }
testing::probe testing::probe::read(const device &gpu) noexcept { return gpu.s->probe; }

device::device(device &&) noexcept = default;
device &device::operator=(device &&) noexcept = default;
device::~device() = default;

result<unsigned> device::enumerate(std::span<device_info> out) noexcept {
    if (vk::device_open.load())
        return fail(error::busy, 0, "a device is open");
    state temporary;
    vk::create_instance(temporary, false)??;
    const auto list = vk::physical_devices(temporary.instance)??;
    unsigned n = 0;
    for (auto pd : list)
        if (n < out.size())
            out[n++] = vk::describe(pd)??;
    return n;
}

namespace {
result<void> create_device(device::state &s) noexcept {
    std::uint32_t families = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(s.physical, &families, nullptr);
    std::vector<VkQueueFamilyProperties> family(families);
    vkGetPhysicalDeviceQueueFamilyProperties(s.physical, &families, family.data());
    constexpr auto wanted = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    s.family = std::uint32_t(std::ranges::find_if(family, [](const auto &f) {
                                 return (f.queueFlags & wanted) == wanted;
                             }) - family.begin());

    if (s.family < families) s.valid_bits = family[s.family].timestampValidBits;
    // Host image copy is used only when it can write straight into the sampling layout.
    if (s.info.caps.host_image_copy) {
        std::array<VkImageLayout, 64> layouts{};
        VkPhysicalDeviceHostImageCopyProperties copy{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_PROPERTIES};
        copy.copyDstLayoutCount = std::uint32_t(layouts.size());
        copy.pCopyDstLayouts = layouts.data();
        VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        props.pNext = &copy;
        vkGetPhysicalDeviceProperties2(s.physical, &props);
        s.host_copy = std::ranges::contains(std::span{layouts}.first(copy.copyDstLayoutCount),
                                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        template for (constexpr auto e : std::meta::enumerators_of(^^format)) {
            constexpr format f = [:e:];
            if (is_depth(f)) continue;
            VkFormatProperties3 features{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3};
            VkFormatProperties2 props2{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2};
            props2.pNext = &features;
            vkGetPhysicalDeviceFormatProperties2(s.physical, vk::to_vk(f), &props2);
            s.host_transfer[std::size_t(f)] = features.optimalTilingFeatures & VK_FORMAT_FEATURE_2_HOST_IMAGE_TRANSFER_BIT;
        }
    }

    const float priority = 1;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = s.family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    vk::core_features core{s.info.caps.api};
    auto enabled=s.info.caps;
    enabled.host_image_copy=s.host_copy;
    core.transfer<true>(enabled);
    core.base.features.samplerAnisotropy=enabled.max_anisotropy>1;

    // Presentation: the swapchain always; maintenance1, present id and present wait when offered.
    auto &c = s.info.caps;
    std::vector<const char *> extensions;
    VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR m1{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR};
    VkPhysicalDevicePresentIdFeaturesKHR id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR};
    VkPhysicalDevicePresentWaitFeaturesKHR wait{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR};
    if (s.presentation) {
        std::uint32_t count = 0;
        vk::checked::vkEnumerateDeviceExtensionProperties(s.physical, nullptr, &count, nullptr)
            ?? vk::as(error::device, "vkEnumerateDeviceExtensionProperties");
        std::vector<VkExtensionProperties> available(count);
        vk::checked::vkEnumerateDeviceExtensionProperties(s.physical, nullptr, &count, available.data())
            ?? vk::as(error::device, "vkEnumerateDeviceExtensionProperties");
        available.resize(count);
        extensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
        // KHR when instance and device both offer it, else EXT when both offer that.
        const char *m1_name =
            s.surface_maintenance_khr && vk::has(available, VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME)
                ? VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME
            : s.surface_maintenance_ext && vk::has(available, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME)
                ? VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME
                : nullptr;
        c.swapchain_maintenance1 = c.swapchain_maintenance1 && m1_name;
        c.present_wait = c.present_wait && c.present_id;
        vk::pnext_chain chain{core.v14};
        if (c.swapchain_maintenance1) {
            extensions.push_back(m1_name);
            m1.swapchainMaintenance1 = VK_TRUE;
            chain(m1);
        }
        if (c.present_id) {
            extensions.push_back(VK_KHR_PRESENT_ID_EXTENSION_NAME);
            id.presentId = VK_TRUE;
            chain(id);
        }
        if (c.present_wait) {
            extensions.push_back(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
            wait.presentWait = VK_TRUE;
            chain(wait);
        }
    } else
        c.swapchain_maintenance1 = c.present_id = c.present_wait = false;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.pNext = &core.base;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = std::uint32_t(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    vk::checked::vkCreateDevice(s.physical, &info, nullptr, &s.handle)
        ?? vk::as(error::device, "vkCreateDevice");
    volkLoadDevice(s.handle);
    vkGetDeviceQueue(s.handle, s.family, 0, &s.queue);
    return {};
}

result<void> create_memory(device::state &s, const device_config &config) noexcept {
    VmaVulkanFunctions functions{};
    functions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    functions.vkGetDeviceProcAddr = vkGetDeviceProcAddr;
    VmaAllocatorCreateInfo allocator{};
    allocator.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
    allocator.physicalDevice = s.physical;
    allocator.device = s.handle;
    allocator.instance = s.instance;
    allocator.vulkanApiVersion = VK_API_VERSION_1_4;
    allocator.pVulkanFunctions = &functions;
    vk::checked::vmaCreateAllocator(&allocator, &s.allocator) ?? vk::as(error::memory, "vmaCreateAllocator");

    VkBufferCreateInfo buffer{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    buffer.size = 65536;
    buffer.usage = vk::any_buffer;
    const std::uint64_t bytes[]{config.buffer_bytes, config.upload_bytes, config.readback_bytes, config.stream_bytes};
    for (auto use : {memory_use::device, memory_use::upload, memory_use::readback, memory_use::stream}) {
        const auto i = std::size_t(use);
        if (!bytes[i])
            continue;
        const auto memory = vk::placement(use);
        std::uint32_t type = 0;
        vk::checked::vmaFindMemoryTypeIndexForBufferInfo(s.allocator, &buffer, &memory, &type)
            ?? vk::as(error::memory, "buffer memory type");
        s.buffer_pools[i] = vk::reserve_pool(s.allocator, type, bytes[i])??;
    }
    if (config.image_bytes) {
        VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        image.imageType = VK_IMAGE_TYPE_2D;
        image.format = VK_FORMAT_R8G8B8A8_UNORM;
        image.extent = {256, 256, 1};
        image.mipLevels = image.arrayLayers = 1;
        image.samples = VK_SAMPLE_COUNT_1_BIT;
        image.usage = vk::any_image;
        const auto memory = vk::placement(memory_use::device);
        std::uint32_t plain = 0, host = 0;
        vk::checked::vmaFindMemoryTypeIndexForImageInfo(s.allocator, &image, &memory, &plain)
            ?? vk::as(error::memory, "image memory type");
        host = plain;
        if (s.host_copy) {
            image.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_HOST_TRANSFER_BIT;
            // Some drivers advertise host copies without a compatible memory type.
            VkDeviceImageMemoryRequirements query{VK_STRUCTURE_TYPE_DEVICE_IMAGE_MEMORY_REQUIREMENTS};
            query.pCreateInfo = &image;
            VkMemoryRequirements2 needs{VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2};
            vkGetDeviceImageMemoryRequirements(s.handle, &query, &needs);
            s.host_copy = needs.memoryRequirements.memoryTypeBits != 0;
            s.info.caps.host_image_copy = s.host_copy;
            if (s.host_copy)
                vk::checked::vmaFindMemoryTypeIndexForImageInfo(s.allocator, &image, &memory, &host)
                    ?? vk::as(error::memory, "host image memory type");
        }
        // Depth compression can require a separate memory type.
        std::uint32_t depth = plain;
        image.format = VK_FORMAT_D32_SFLOAT;
        // Every usage image_desc allows with depth_target, so a sampled or copied depth image fits.
        image.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                      VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        vk::checked::vmaFindMemoryTypeIndexForImageInfo(s.allocator, &image, &memory, &depth)
            ?? vk::as(error::memory, "depth image memory type");
        // One pool per distinct memory type, splitting the reservation evenly between them.
        const bool own_host = host != plain, own_depth = depth != plain && depth != host;
        const auto share = config.image_bytes / (1u + own_host + own_depth);
        s.image_pool = vk::reserve_pool(s.allocator, plain, share)??;
        s.host_image_pool = own_host ? vk::reserve_pool(s.allocator, host, share)?? : s.image_pool;
        s.depth_image_pool = own_depth ? vk::reserve_pool(s.allocator, depth, share)??
                             : depth == host ? s.host_image_pool
                                             : s.image_pool;
    }
    // Each frame's share starts on a 256-byte boundary, the largest nonCoherentAtomSize Vulkan
    // allows, so flushing one frame's range never touches another's.
    s.ring_share = (config.ring_bytes + 255) & ~std::uint64_t(255);
    if (s.ring_share)
        s.ring = vk::dedicated(s.allocator, s.handle, s.ring_share * config.frames_in_flight, memory_use::stream,
                               vk::any_buffer)??;
    if (config.staging_bytes)
        s.staging = vk::dedicated(s.allocator, s.handle, config.staging_bytes, memory_use::upload,
                                  VK_BUFFER_USAGE_TRANSFER_SRC_BIT)??;
    return {};
}

result<void> create_bindless(device::state &s, const device_config &config) noexcept {
    constexpr auto flags = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
    const VkDescriptorSetLayoutBinding bindings[]{
        {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, config.images, (VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT), nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, config.images, (VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT), nullptr},
        {2, VK_DESCRIPTOR_TYPE_SAMPLER, config.samplers, (VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT), nullptr},
    };
    const VkDescriptorBindingFlags binding_flags[]{flags, flags, flags};
    VkDescriptorSetLayoutBindingFlagsCreateInfo extended{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    extended.bindingCount = 3;
    extended.pBindingFlags = binding_flags;
    VkDescriptorSetLayoutCreateInfo layout{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    layout.pNext = &extended;
    layout.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    layout.bindingCount = 3;
    layout.pBindings = bindings;
    vk::checked::vkCreateDescriptorSetLayout(s.handle, &layout, nullptr, &s.bindless_layout)
        ?? vk::as(error::device, "bindless layout");
    const VkDescriptorPoolSize sizes[]{{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, config.images},
                                       {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, config.images},
                                       {VK_DESCRIPTOR_TYPE_SAMPLER, config.samplers}};
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    pool.maxSets = 1;
    pool.poolSizeCount = 3;
    pool.pPoolSizes = sizes;
    vk::checked::vkCreateDescriptorPool(s.handle, &pool, nullptr, &s.descriptors)
        ?? vk::as(error::device, "bindless pool");
    VkDescriptorSetAllocateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    set.descriptorPool = s.descriptors;
    set.descriptorSetCount = 1;
    set.pSetLayouts = &s.bindless_layout;
    vk::checked::vkAllocateDescriptorSets(s.handle, &set, &s.bindless)
        ?? vk::as(error::device, "bindless set");
    VkPushConstantRange range{(VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT), 0, push_bytes};
    VkPipelineLayoutCreateInfo pipeline{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pipeline.setLayoutCount = 1;
    pipeline.pSetLayouts = &s.bindless_layout;
    pipeline.pushConstantRangeCount = 1;
    pipeline.pPushConstantRanges = &range;
    vk::checked::vkCreatePipelineLayout(s.handle, &pipeline, nullptr, &s.layout)
        ?? vk::as(error::device, "vkCreatePipelineLayout");
    return {};
}

result<void> create_commands(vk::frame &f, VkDevice device, std::uint32_t family) noexcept {
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pool.queueFamilyIndex = family;
    vk::checked::vkCreateCommandPool(device, &pool, nullptr, &f.pool)
        ?? vk::as(error::device, "vkCreateCommandPool");
    VkCommandBufferAllocateInfo buffer{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    buffer.commandPool = f.pool;
    buffer.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    buffer.commandBufferCount = 1;
    vk::checked::vkAllocateCommandBuffers(device, &buffer, &f.commands)
        ?? vk::as(error::device, "vkAllocateCommandBuffers");
    return {};
}
}

result<ticket> device::state::submit_frame(recorder &r, VkSemaphore wait_on, VkSemaphore signal) noexcept {
    if constexpr (probing)
        if (probe.armed != fault_site::none || probe.hits) [[unlikely]] ++probe.attempts;
    recording = false;
    ++frame_index;
    auto commands = static_cast<VkCommandBuffer>(std::exchange(r.commands, nullptr));
    r.s = nullptr;
    if (r.used) {
        auto flushed = checked_call(fault_site::flush, VK_ERROR_OUT_OF_HOST_MEMORY, [&] {
            return vk::checked::vmaFlushAllocation(allocator, ring.allocation, r.frame * ring_share, r.used);
        });
        if (!flushed) return poison(vk::as(error::device, "vmaFlushAllocation")(flushed.error()));
    }
    if (timestamps)
        vkCmdWriteTimestamp2(commands, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, timestamps, 2*r.frame+1);
    const auto start = measure_cpu ? hoshino::clock::qpc() : 0;
    auto submitted = submit_commands(*this, commands, wait_on, signal);
    if (measure_cpu) costs.submit += hoshino::clock::qpc() - start;
    if (!submitted) return poison(submitted.error());
    const auto t = *submitted;
    frames[r.frame].last = t;
    return t;
}

result<device> device::open(const device_config &config) noexcept {
    if (config.frames_in_flight < 2 || config.frames_in_flight > 3 || !config.buffers || !config.images ||
        !config.pipelines || !config.samplers)
        return fail(error::argument, 0, "device_config");
    if (vk::device_open.exchange(true))
        return fail(error::busy, 0, "one device per process");
    std::unique_ptr<state> s(new (std::nothrow) state);
    if (!s) {
        vk::device_open.store(false);
        return fail(error::memory, 0, "device state");
    }
    s->owner = true;
    s->trace = config.trace; // before the messenger exists
    vk::create_instance(*s, config.validation, config.presentation)??;

    // Choose: the preferred name if it is eligible, otherwise the highest rank.
    const auto list = vk::physical_devices(s->instance)??;
    std::int64_t best = -1;
    for (auto pd : list) {
        auto info = vk::describe(pd)??;
        const auto score = rank(info.caps, config.presentation);
        if (!config.prefer.empty() && info.label().find(config.prefer) != std::string_view::npos) {
            meets_contract(info.caps, config.presentation)??;
            s->physical = pd;
            s->info = info;
            break;
        }
        if (score > best) {
            best = score;
            s->physical = pd;
            s->info = info;
        }
    }
    if (!s->physical || rank(s->info.caps, config.presentation) < 0)
        return fail(error::no_device, 0, config.prefer.empty() ? "no device meets the Vulkan 1.4 contract"
                                                               : "no device matches device_config::prefer");
    create_device(*s)??;
    create_memory(*s, config)??;

    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    semaphore.pNext = &type;
    vk::checked::vkCreateSemaphore(s->handle, &semaphore, nullptr, &s->timeline)
        ?? vk::as(error::device, "timeline semaphore");
    create_bindless(*s, config)??;

    s->frame_count = config.frames_in_flight;
    s->measure_cpu = config.measure_cpu;
    if (config.measure_gpu || (config.optional_gpu_timing && s->valid_bits)) {
        if (!s->valid_bits) return fail(error::contract, 0, "queue timestamps unavailable");
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(s->physical, &props);
        s->period_ns = props.limits.timestampPeriod;
        VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        q.queryType = VK_QUERY_TYPE_TIMESTAMP;
        q.queryCount = s->frame_count * 2;
        vk::checked::vkCreateQueryPool(s->handle, &q, nullptr, &s->timestamps)
            ?? vk::as(error::device, "frame timestamps");
    }
    for (unsigned i = 0; i < s->frame_count; ++i)
        create_commands(s->frames[i], s->handle, s->family)??;
    create_commands(s->transfers, s->handle, s->family)??;
    std::size_t capacity=0;
    template for(constexpr auto field:pools) {
        auto n=config.[:capacity_of(field):];
        auto reserved = std::remove_cvref_t<decltype(s->[:field:])>::open(n);
        if (!reserved) return fail(error::memory, 0, "resource pools");
        s->[:field:] = std::move(*reserved);
        capacity+=n;
    }
    s->retired.resize(capacity);
    return device(std::move(s));
}

const device_info &device::info() const noexcept { return s->info; }

validation_report device::validation() const noexcept {
    validation_report r{s->errors.load(), s->warnings.load(), s->notices.load(), {}};
    if (s->noted.load(std::memory_order_acquire) == 2)
        r.first = s->first;
    return r;
}

void device::destroy_slot(resource_kind what,std::uint32_t index,std::uint32_t generation) noexcept {
    auto retire=[&]<resource_kind K>(auto &pool,handle<K> h) {
        auto *slot=pool.get(h);
        if(!slot) return;
        if constexpr(K==resource_kind::image) {
            if(slot->swapchain) return;
        }
        (void)pool.retire(h);
        s->retire(K,index);
    };
    template for(constexpr auto field:pools) {
        constexpr auto k=pool_kind(field);
        if(what==k) return retire(s->[:field:],handle<k>{index,generation});
    }
}

result<std::uint64_t> device::address(buffer_handle h) noexcept {
    s->check_fault()??;
    auto *b = s->buffers.get(h);
    if (!b)
        return fail(error::stale, 0, "buffer");
    VkBufferDeviceAddressInfo info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    info.buffer = b->buffer;
    return vkGetBufferDeviceAddress(s->handle, &info);
}
result<std::uint32_t> device::index(image_handle h) noexcept {
    s->check_fault()??;
    if (!s->images.get(h))
        return fail(error::stale, 0, "image");
    return h.slot;
}
result<std::uint32_t> device::index(sampler_handle h) noexcept {
    s->check_fault()??;
    if (!s->samplers.get(h))
        return fail(error::stale, 0, "sampler");
    return h.slot;
}

result<std::span<std::byte>> device::map(buffer_handle h) noexcept {
    s->check_fault()??;
    auto *b = s->buffers.get(h);
    if (!b)
        return fail(error::stale, 0, "buffer");
    if (!b->mapped)
        return fail(error::argument, 0, "map: device-only buffer");
    if (b->memory == memory_use::readback)
        vk::checked::vmaInvalidateAllocation(s->allocator, b->allocation, 0, VK_WHOLE_SIZE)
            ?? vk::as(error::device, "vmaInvalidateAllocation");
    return std::span{b->mapped, std::size_t(b->bytes)};
}

result<void> device::flush(buffer_handle h) noexcept {
    s->check_fault()??;
    auto *b = s->buffers.get(h);
    if (!b)
        return fail(error::stale, 0, "buffer");
    vk::checked::vmaFlushAllocation(s->allocator, b->allocation, 0, VK_WHOLE_SIZE)
        ?? vk::as(error::device, "vmaFlushAllocation");
    return {};
}

result<void> device::wait(ticket t, std::uint64_t timeout_ns) noexcept {
    s->check_fault()??;
    if (t > s->next)
        return fail(error::argument, 0, "wait: ticket not submitted");
    VkSemaphoreWaitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
    info.semaphoreCount = 1;
    info.pSemaphores = &s->timeline;
    info.pValues = &t;
    const auto r = vk::checked::vkWaitSemaphores(s->handle, &info, timeout_ns)
                       ?? vk::as(error::device, "vkWaitSemaphores");
    if (r == VK_TIMEOUT)
        return fail(error::timeout, r, "vkWaitSemaphores");
    return {};
}

bool device::recording() const noexcept { return s->recording; }
result<void> device::reclaim() noexcept {
    if(s->recording) return fail(error::busy,0,"reclaim while recording");
    wait(s->next)??;
    s->collect(s->next);
    return {};
}
result<ticket> device::completed() noexcept {
    s->check_fault()??;
    ticket value = 0;
    vk::checked::vkGetSemaphoreCounterValue(s->handle, s->timeline, &value)
        ?? vk::as(error::device, "vkGetSemaphoreCounterValue");
    return value;
}

frame_costs device::costs() const noexcept { return s->costs; }

result<double> device::gpu_nanoseconds(ticket t) noexcept {
    s->check_fault()??;
    if (!s->timestamps || !t) return fail(error::argument, 0, "frame timing disabled or invalid");
    for (unsigned i = 0; i < s->frame_count; ++i) {
        if (s->frames[i].last != t || (s->recording && i == s->frame_index % s->frame_count)) continue;
        if ((completed()??) < t) return fail(error::busy, 0, "frame in flight");
        std::uint64_t stamp[2]{};
        auto status = vk::checked::vkGetQueryPoolResults(s->handle, s->timestamps, 2*i, 2, sizeof stamp, stamp,
                                                         sizeof stamp[0], VK_QUERY_RESULT_64_BIT)
                          ?? vk::as(error::device, "frame timestamps");
        if (status == VK_NOT_READY) return fail(error::busy, 0, "timestamp unavailable");
        return double((stamp[1] - stamp[0]) & (~0ull >> (64 - s->valid_bits))) * s->period_ns;
    }
    return fail(error::stale, 0, "frame timestamp expired");
}

ticket device::submitted() const noexcept { return s->next; }
result<recorder> device::record() noexcept {
    s->check_fault()??;
    if (s->recording)
        return fail(error::busy, 0, "a recorder is active");
    // Staging uploads also take tickets, so frames rotate by their own count.
    const unsigned slot = unsigned(s->frame_index % s->frame_count);
    auto &f = s->frames[slot];
    s->costs = {};
    s->timed(s->costs.slot, [&] { return wait(f.last); })??;
    s->collect(completed()??);
    vk::checked::vkResetCommandPool(s->handle, f.pool, 0) ?? vk::as(error::device, "vkResetCommandPool");
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vk::checked::vkBeginCommandBuffer(f.commands, &begin) ?? vk::as(error::device, "vkBeginCommandBuffer");
    if (s->timestamps) {
        vkCmdResetQueryPool(f.commands, s->timestamps, 2*slot, 2);
        vkCmdWriteTimestamp2(f.commands, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, s->timestamps, 2*slot);
    }
    // The bindless table is bound once per command buffer.
    vkCmdBindDescriptorSets(f.commands, VK_PIPELINE_BIND_POINT_GRAPHICS, s->layout, 0, 1, &s->bindless, 0, nullptr);
    s->recording = true;
    return recorder(s.get(), f.commands, slot);
}

result<ticket> device::submit(recorder &&r) noexcept {
    s->check_fault()??;
    if (r.s != s.get() || !s->recording)
        return fail(error::argument, 0, "submit: recorder belongs elsewhere");
    if (r.target)
        return fail(error::argument, 0, "submit: rendering is still open");
    if (r.acquired)
        return fail(error::argument, 0, "submit: a swapchain frame goes through surface::present");
    return s->submit_frame(r);
}
}
