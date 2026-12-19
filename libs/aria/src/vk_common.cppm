module;
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define VK_USE_PLATFORM_WIN32_KHR
#include <volk.h>
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#include <vma/vk_mem_alloc.h>
module aria:vk_common;
import std;
import hoshino;
import :policy;
import :types;
import :device;
import :surface;

namespace aria::vk {
namespace checked {}
constexpr hoshino::win32::adapter calls[]{
    {^^::volkInitialize},
    {^^::vkEnumerateInstanceLayerProperties},
    {^^::vkCreateInstance},
    {^^::vkCreateDebugUtilsMessengerEXT},
    {^^::vkEnumeratePhysicalDevices},
    {^^::vkEnumerateDeviceExtensionProperties},
    {^^::vkCreateDevice},
    {^^::vkCreateSemaphore},
    {^^::vkWaitSemaphores},
    {^^::vkGetSemaphoreCounterValue},
    {^^::vkCreateCommandPool},
    {^^::vkAllocateCommandBuffers},
    {^^::vkResetCommandPool},
    {^^::vkBeginCommandBuffer},
    {^^::vkCreateQueryPool},
    {^^::vkGetQueryPoolResults},
    {^^::vkEndCommandBuffer},
    {^^::vkQueueSubmit2},
    {^^::vkCreateDescriptorSetLayout},
    {^^::vkCreateDescriptorPool},
    {^^::vkAllocateDescriptorSets},
    {^^::vkCreatePipelineLayout},
    {^^::vkCreateGraphicsPipelines},
    {^^::vkGetPhysicalDeviceImageFormatProperties},
    {^^::vkCreateImageView},
    {^^::vkCreateSampler},
    {^^::vkTransitionImageLayout},
    {^^::vkCopyMemoryToImage},
    {^^::vkEnumerateInstanceExtensionProperties},
    {^^::vkCreateWin32SurfaceKHR},
    {^^::vkGetPhysicalDeviceSurfaceSupportKHR},
    {^^::vkGetPhysicalDeviceSurfaceCapabilitiesKHR},
    {^^::vkGetPhysicalDeviceSurfaceCapabilities2KHR},
    {^^::vkGetPhysicalDeviceSurfaceFormatsKHR},
    {^^::vkGetPhysicalDeviceSurfacePresentModesKHR},
    {^^::vkCreateSwapchainKHR},
    {^^::vkGetSwapchainImagesKHR},
    {^^::vkAcquireNextImageKHR},
    {^^::vkQueuePresentKHR},
    {^^::vkWaitForPresentKHR},
    {^^::vkCreateFence},
    {^^::vkWaitForFences},
    {^^::vkResetFences},
    {^^::vkGetFenceStatus},
    {^^::vkDeviceWaitIdle},
    {^^::vmaCreateAllocator},
    {^^::vmaFindMemoryTypeIndexForBufferInfo},
    {^^::vmaFindMemoryTypeIndexForImageInfo},
    {^^::vmaCreatePool},
    {^^::vmaCreateBuffer},
    {^^::vmaCreateImage},
    {^^::vmaInvalidateAllocation},
    {^^::vmaFlushAllocation},
};
consteval { hoshino::win32::inject_checked(^^checked, calls); }

inline auto as(error kind, std::string_view where) noexcept {
    return [=](std::error_code e) noexcept {
        const auto code = e.value();
        const auto mapped = code == VK_ERROR_DEVICE_LOST                                              ? error::lost
                            : code == VK_ERROR_OUT_OF_HOST_MEMORY || code == VK_ERROR_OUT_OF_DEVICE_MEMORY ? error::memory
                                                                                                           : kind;
        return failure{mapped, code, where};
    };
}

// Command memory belongs to the frame pool. Driver growth is outside the host allocation audit.
consteval {
    namespace m = std::meta;
    std::size_t modeled = 0;
    for (auto v : m::members_of(^^::, m::access_context::unchecked()))
        if (m::is_variable(v) && m::has_identifier(v) && m::identifier_of(v).starts_with("vkCmd") &&
            m::is_pointer_type(m::type_of(v))) {
            m::effects::model(v, m::effects::performs{});
            ++modeled;
        }
    if (modeled < 100) throw "aria: expected volk's vkCmd* entry points";
}

// Keep Vulkan declarations private to this partition. Each enumerator
// maps a public usage bit to the corresponding native flag.
struct source_bit { unsigned mask; };
enum class buffer_flags : unsigned {
    source [[=source_bit{buffer_usage::copy_source}]]=VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
    destination [[=source_bit{buffer_usage::copy_dest}]]=VK_BUFFER_USAGE_TRANSFER_DST_BIT,
    storage [[=source_bit{buffer_usage::storage}]]=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
    index [[=source_bit{buffer_usage::index}]]=VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
    indirect [[=source_bit{buffer_usage::indirect}]]=VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
    uniform [[=source_bit{buffer_usage::uniform}]]=VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
};
enum class image_flags : unsigned {
    color [[=source_bit{image_usage::color_target}]]=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
    sampled [[=source_bit{image_usage::sampled}]]=VK_IMAGE_USAGE_SAMPLED_BIT,
    storage [[=source_bit{image_usage::storage}]]=VK_IMAGE_USAGE_STORAGE_BIT,
    source [[=source_bit{image_usage::copy_source}]]=VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
    destination [[=source_bit{image_usage::copy_dest}]]=VK_IMAGE_USAGE_TRANSFER_DST_BIT,
    depth [[=source_bit{image_usage::depth_target}]]=VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
};
template<class Flags> constexpr unsigned usage_flags(unsigned bits) noexcept {
    unsigned native=0;
    template for (constexpr auto entry : std::meta::enumerators_of(^^Flags)) {
        constexpr auto source=*std::meta::annotation_of<source_bit>(entry);
        if(bits&source.mask) native|=std::to_underlying([:entry:]);
    }
    return native;
}
struct vk_map { std::meta::info of, native; };
enum class [[=vk_map{^^format, ^^VkFormat}]] format_map : std::underlying_type_t<VkFormat> {
    rgba8_unorm = VK_FORMAT_R8G8B8A8_UNORM, bgra8_unorm = VK_FORMAT_B8G8R8A8_UNORM,
    rgba8_srgb = VK_FORMAT_R8G8B8A8_SRGB, bgra8_srgb = VK_FORMAT_B8G8R8A8_SRGB, d32_sfloat = VK_FORMAT_D32_SFLOAT,
};
enum class [[=vk_map{^^filter, ^^VkFilter}]] filter_map : std::underlying_type_t<VkFilter> {
    nearest = VK_FILTER_NEAREST, linear = VK_FILTER_LINEAR,
};
enum class [[=vk_map{^^address, ^^VkSamplerAddressMode}]] address_map : std::underlying_type_t<VkSamplerAddressMode> {
    repeat = VK_SAMPLER_ADDRESS_MODE_REPEAT, clamp = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
};
enum class [[=vk_map{^^topology, ^^VkPrimitiveTopology}]] topology_map : std::underlying_type_t<VkPrimitiveTopology> {
    triangle_list = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, triangle_strip = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
    line_list = VK_PRIMITIVE_TOPOLOGY_LINE_LIST, line_strip = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
    point_list = VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
};
enum class [[=vk_map{^^cull_mode, ^^VkCullModeFlags}]] cull_map : VkCullModeFlags {
    none = VK_CULL_MODE_NONE, front = VK_CULL_MODE_FRONT_BIT, back = VK_CULL_MODE_BACK_BIT,
    front_and_back = VK_CULL_MODE_FRONT_AND_BACK,
};
enum class [[=vk_map{^^front_face, ^^VkFrontFace}]] face_map : std::underlying_type_t<VkFrontFace> {
    counter_clockwise = VK_FRONT_FACE_COUNTER_CLOCKWISE, clockwise = VK_FRONT_FACE_CLOCKWISE,
};
enum class [[=vk_map{^^compare, ^^VkCompareOp}]] compare_map : std::underlying_type_t<VkCompareOp> {
    never = VK_COMPARE_OP_NEVER, less = VK_COMPARE_OP_LESS, equal = VK_COMPARE_OP_EQUAL,
    less_or_equal = VK_COMPARE_OP_LESS_OR_EQUAL, greater = VK_COMPARE_OP_GREATER,
    not_equal = VK_COMPARE_OP_NOT_EQUAL, greater_or_equal = VK_COMPARE_OP_GREATER_OR_EQUAL,
    always = VK_COMPARE_OP_ALWAYS,
};
enum class [[=vk_map{^^index_type, ^^VkIndexType}]] index_map : std::underlying_type_t<VkIndexType> {
    u16 = VK_INDEX_TYPE_UINT16, u32 = VK_INDEX_TYPE_UINT32,
};
enum class [[=vk_map{^^present_mode, ^^VkPresentModeKHR}]] present_map : std::underlying_type_t<VkPresentModeKHR> {
    fifo = VK_PRESENT_MODE_FIFO_KHR, mailbox = VK_PRESENT_MODE_MAILBOX_KHR, immediate = VK_PRESENT_MODE_IMMEDIATE_KHR,
};

template<class E> consteval std::meta::info mirror_of() {
    std::meta::info found{};
    // This namespace also contains templates, which are not annotation subjects.
    for (auto m : std::meta::members_of(^^aria::vk, std::meta::access_context::unchecked())) {
        if (!std::meta::is_type(m) || !std::meta::is_enum_type(m)) continue;
        auto map = std::meta::annotation_of<vk_map>(m);
        if (!map || map->of != ^^E) continue;
        if (found != std::meta::info{}) throw "vk_map: two mirrors for one enum";
        found = m;
    }
    if (found == std::meta::info{}) throw "vk_map: an enum without a mirror";
    return found;
}
template<class E> struct native_values {
    static constexpr auto mirror = mirror_of<E>();
    using native = [:std::meta::annotation_of<vk_map>(mirror)->native:];
    static constexpr auto publics = std::define_static_array(std::meta::enumerators_of(^^E));
    static constexpr auto mirrors = std::define_static_array(std::meta::enumerators_of(mirror));
    static_assert(publics.size() == mirrors.size(), "vk_map: a mirror enumerator without a public one");
    static constexpr auto table = [] consteval {
        std::array<native, publics.size()> out{};
        template for (constexpr auto e : publics) {
            static_assert(std::size_t(std::to_underlying([:e:])) < publics.size(), "vk_map: public values must be dense");
            bool paired = false;
            template for (constexpr auto m : mirrors) {
                if constexpr (std::meta::identifier_of(m) == std::meta::identifier_of(e)) {
                    out[std::to_underlying([:e:])] = native(std::to_underlying([:m:]));
                    paired = true;
                }
            }
            if (!paired) throw "vk_map: a public enumerator without a native value";
        }
        return out;
    }();
};
// Whether e names an enumerator (public enums arrive from callers as raw values).
template<class E> constexpr bool known(E e) noexcept {
    return std::size_t(std::to_underlying(e)) < native_values<E>::table.size();
}
template<class E> constexpr auto to_vk(E e) noexcept {
    using native = native_values<E>::native;
    return known(e) ? native_values<E>::table[std::to_underlying(e)] : native{};
}
static_assert(to_vk(format::bgra8_srgb) == VK_FORMAT_B8G8R8A8_SRGB && to_vk(address::clamp) == VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE &&
              to_vk(cull_mode::front_and_back) == VK_CULL_MODE_FRONT_AND_BACK && to_vk(present_mode::immediate) == VK_PRESENT_MODE_IMMEDIATE_KHR);

struct usage {
    VkPipelineStageFlags2 stage;
    VkAccessFlags2 access;
};
constexpr usage usage_of(VkImageLayout layout) noexcept {
    return match (layout) -> usage {
        case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL => usage{VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT};
        case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL => usage{VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT};
        case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL => usage{VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT};
        case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL => usage{VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                VK_ACCESS_2_SHADER_SAMPLED_READ_BIT};
        case VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL => usage{VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT};
    // Presentation reads after the submission's semaphore signal, so no access is named; the stage
    // chains with the acquire semaphore's wait.
        case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR => usage{VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_NONE};
        case _ => usage{VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE};
    };
}

struct buffer_slot {
    VkBuffer buffer{};
    VmaAllocation allocation{};
    std::byte *mapped{};
    VkDeviceSize bytes{};
    memory_use memory{};
    unsigned usage{}; // buffer_usage bits it was created with
};
struct image_slot {
    VkImage image{};
    VkImageView view{};
    VmaAllocation allocation{};
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    std::uint32_t width{}, height{};
    std::uint8_t mips{1},samples{1};
    bool host{}; // host: created for host image copy
    bool depth{};        // depth aspect
    format pixels{};
    bool defined{};
    bool swapchain{};    // owned by a swapchain: Aria destroys only the view
    unsigned usage{};    // image_usage bits it was created with (color_target for swapchain images)
};
struct pipeline_slot {
    VkPipeline pipeline{};
    format color{};
    bool depth{};
    topology primitive{};
    std::uint8_t samples{1};
};
struct sampler_slot {
    VkSampler sampler{};
};
template <class Slot, resource_kind K> using pool = hoshino::slot_pool<Slot, kind_tag<K>>;
template <class Pool> result<std::uint32_t> available(const Pool &p) noexcept {
    if (auto i = p.next_free()) return *i;
    return fail(error::capacity);
}
using kind=resource_kind;
struct retired {
    kind what;
    std::uint32_t slot;
    ticket at;
};
struct frame {
    VkCommandPool pool{};
    VkCommandBuffer commands{};
    ticket last{};
};
// A persistently mapped dedicated allocation: the per-frame ring or the staging buffer.
struct mapped_buffer {
    VkBuffer buffer{};
    VmaAllocation allocation{};
    std::byte *data{};
    std::uint64_t address{}, bytes{};
};
inline std::atomic<bool> device_open{false};

VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
                                         const VkDebugUtilsMessengerCallbackDataEXT *, void *) noexcept;
// VMA placement for each memory class (device pools, staging, readback and the frame ring).
inline VmaAllocationCreateInfo placement(memory_use use) noexcept {
    VmaAllocationCreateInfo c{};
    match (use) {
        case memory_use::device => {
            c.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        }
        case memory_use::upload => {
            c.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
            c.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        }
        case memory_use::readback => {
            c.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
            c.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        }
        case memory_use::stream => {
            c.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
            c.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
            c.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
        }
    }
    return c;
}
}

namespace aria {
using fault_site = testing::point;
// The member name selects the matching capacity in device_config.
struct resource_pools {
    [[=resource_kind::buffer]] vk::pool<vk::buffer_slot, resource_kind::buffer> buffers;
    [[=resource_kind::image]] vk::pool<vk::image_slot, resource_kind::image> images;
    [[=resource_kind::pipeline]] vk::pool<vk::pipeline_slot, resource_kind::pipeline> pipelines;
    [[=resource_kind::sampler]] vk::pool<vk::sampler_slot, resource_kind::sampler> samplers;
};
inline constexpr auto pools=std::define_static_array(std::meta::nonstatic_data_members_of(
    ^^resource_pools,std::meta::access_context::unprivileged()));
consteval resource_kind pool_kind(std::meta::info field) {
    return std::meta::extract<resource_kind>(std::meta::annotations_of_with_type(field,^^resource_kind).front());
}
consteval std::meta::info capacity_of(std::meta::info pool) {
    using namespace std::meta;
    for(auto f:nonstatic_data_members_of(^^device_config,access_context::unprivileged()))
        if(identifier_of(f)==identifier_of(pool)) return f;
    throw "missing resource capacity";
}
struct device::state : resource_pools {
    VkInstance instance{};
    VkDebugUtilsMessengerEXT messenger{};
    VkPhysicalDevice physical{};
    VkDevice handle{};
    VkQueue queue{};
    std::uint32_t family{};
    VmaAllocator allocator{};
    VkSemaphore timeline{};
    VkDescriptorSetLayout bindless_layout{};
    VkDescriptorPool descriptors{};
    VkDescriptorSet bindless{};
    VkPipelineLayout layout{};
    // One pool per memory_use, and up to three for images: host-copy and depth images may each need another memory type.
    std::array<VmaPool, 4> buffer_pools{};
    VmaPool image_pool{}, host_image_pool{}, depth_image_pool{};
    bool host_copy{};                        // host image copy is enabled and lands in SHADER_READ_ONLY
    // Per format: optimal-tiling host image transfer. Sized from the enumeration.
    std::array<bool, std::meta::enumerators_of(^^format).size()> host_transfer{};
    vk::mapped_buffer ring{}, staging{};
    vk::frame transfers{};                   // the staging upload command buffer
    device_info info{};
    std::atomic<std::uint64_t> errors{}, warnings{}, notices{};
    // The first validation message: 0 empty, 1 being written, 2 ready. The callback may run on any
    // thread, so a reader copies `first` only after the writer has published it.
    std::atomic<std::uint8_t> noted{};
    std::array<char, 512> first{};
    trace_ref trace{};
    std::vector<vk::retired> retired; // a ring: [head, head + count)
    std::size_t head{}, count{};
    std::array<vk::frame, 3> frames{};
    unsigned frame_count{};
    VkQueryPool timestamps{};
    unsigned valid_bits{};
    double period_ns{};
    bool measure_cpu{};
    frame_costs costs{};
    template<class Call> auto timed(std::uint64_t &ticks, Call call) noexcept {
        if (!measure_cpu) return call();
        const auto before = hoshino::clock::qpc();
        auto r = call();
        ticks += hoshino::clock::qpc() - before;
        return r;
    }
    std::uint64_t ring_share{};  // each frame's bytes of the ring, a multiple of 256
    ticket next{};               // the last submitted ticket, frames and uploads alike
    std::uint64_t frame_index{}; // frames submitted; only frames rotate the frame slots
    unsigned surfaces{};         // live surfaces, which must go before the device
    bool recording{}, owner{};
    std::optional<failure> fault;
    [[=hoshino::hot]] result<void> check_fault() const noexcept {
        if (case {auto reason} = fault) return std::unexpected(reason);
        return {};
    }
    static constexpr bool probing=testing::enabled;
    testing::probe probe{};
    bool armed(fault_site point) const noexcept { return probing && probe.armed==point; }
    bool inject(fault_site point) noexcept {
        if (!armed(point)) [[likely]] return false;
        probe.armed = fault_site::none;
        ++probe.hits;
        return true;
    }
    // The one-shot probe substitutes the checked API result. Keep all error
    // mapping, ownership transitions and retry policy on the production path.
    template<class Call>
    auto checked_call(fault_site site, VkResult fault_code, Call call) noexcept -> decltype(call()) {
        if (inject(site))
            return std::unexpected(std::error_code(fault_code, hoshino::win32::status_category()));
        return call();
    }
    // A failed submission cannot be replayed safely. Layouts may already be advanced.
    std::unexpected<failure> poison(failure e) noexcept {
        recording = false;
        if (!fault) fault = e;
        return std::unexpected(*fault);
    }
    bool presentation{};                                      // surfaces and the swapchain are enabled
    // Instance and device maintenance extensions can come from different providers.
    bool surface_maintenance_khr{}, surface_maintenance_ext{};

    // Ends and submits a frame's command buffer, waiting on and signalling the binary semaphores
    // when given. The device can record again even if this fails.
    result<ticket> submit_frame(recorder &r, VkSemaphore wait = {}, VkSemaphore signal = {}) noexcept;

    void free_object(vk::buffer_slot &b) {vmaDestroyBuffer(allocator,b.buffer,b.allocation);}
    void free_object(vk::image_slot &m) {
        if(m.view) vkDestroyImageView(handle,m.view,nullptr);
        if(!m.swapchain) vmaDestroyImage(allocator,m.image,m.allocation);
    }
    void free_object(vk::pipeline_slot &p) {vkDestroyPipeline(handle,p.pipeline,nullptr);}
    void free_object(vk::sampler_slot &p) {vkDestroySampler(handle,p.sampler,nullptr);}
    void release(vk::kind what,std::uint32_t index) noexcept {
        template for(constexpr auto field:pools) {
            if(what==pool_kind(field)) {
                auto &pool=this->[:field:];
                free_object(pool[index]);
                if(pool.live(index)) (void)pool.retire(pool.at_slot(index));
                pool.recycle(index);
                return;
            }
        }
    }
    void retire(vk::kind what, std::uint32_t i) noexcept {
        // Capacity equals the pools' total, so the ring cannot overflow. An active recorder may
        // already reference the resource, and it submits as next + 1.
        retired[(head + count++) % retired.size()] = {what, i, next + (recording ? 1 : 0)};
    }
    void collect(ticket done) noexcept {
        while (count && retired[head].at <= done) {
            release(retired[head].what, retired[head].slot);
            head = (head + 1) % retired.size();
            --count;
        }
    }
    template <class Pool> void release_live(Pool &p, vk::kind what) noexcept {
        while (!p.empty())
            release(what, p.live_slots().back());
    }
    ~state() {
        if (surfaces) {
            // Fail fast: a surface holds this state and its swapchain needs the device.
            std::println("aria: device destroyed while {} surface(s) are alive", surfaces);
            std::abort();
        }
        if (handle) {
            vkDeviceWaitIdle(handle);
            if (timestamps) vkDestroyQueryPool(handle, timestamps, nullptr);
            collect(~0ull);
            template for(constexpr auto field:pools) {
                release_live(this->[:field:],pool_kind(field));
            }
            for (auto *b : {&ring, &staging})
                if (b->buffer)
                    vmaDestroyBuffer(allocator, b->buffer, b->allocation);
            for (auto &f : frames)
                if (f.pool)
                    vkDestroyCommandPool(handle, f.pool, nullptr);
            if (transfers.pool)
                vkDestroyCommandPool(handle, transfers.pool, nullptr);
            if (layout)
                vkDestroyPipelineLayout(handle, layout, nullptr);
            if (descriptors)
                vkDestroyDescriptorPool(handle, descriptors, nullptr);
            if (bindless_layout)
                vkDestroyDescriptorSetLayout(handle, bindless_layout, nullptr);
            if (timeline)
                vkDestroySemaphore(handle, timeline, nullptr);
            for (auto p : buffer_pools)
                if (p)
                    vmaDestroyPool(allocator, p);
            if (depth_image_pool && depth_image_pool != image_pool && depth_image_pool != host_image_pool)
                vmaDestroyPool(allocator, depth_image_pool);
            if (host_image_pool && host_image_pool != image_pool)
                vmaDestroyPool(allocator, host_image_pool);
            if (image_pool)
                vmaDestroyPool(allocator, image_pool);
            if (allocator)
                vmaDestroyAllocator(allocator);
            vkDestroyDevice(handle, nullptr);
        }
        if (messenger)
            vkDestroyDebugUtilsMessengerEXT(instance, messenger, nullptr);
        if (instance)
            vkDestroyInstance(instance, nullptr);
        if (owner)
            vk::device_open.store(false);
    }
};
}

namespace aria {
// Submits one command buffer that signals the next ticket. A swapchain frame also waits for the
// image's acquire semaphore before writing color and signals its present semaphore.
inline result<ticket> submit_commands(device::state &s, VkCommandBuffer commands, VkSemaphore acquired = {},
                               VkSemaphore rendered = {}) noexcept {
    vk::checked::vkEndCommandBuffer(commands) ?? vk::as(error::device, "vkEndCommandBuffer");
    const ticket t = s.next + 1;
    VkCommandBufferSubmitInfo buffer{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    buffer.commandBuffer = commands;
    VkSemaphoreSubmitInfo signal[2]{{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}, {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}};
    signal[0].semaphore = s.timeline;
    signal[0].value = t;
    signal[0].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    signal[1].semaphore = rendered;
    signal[1].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    wait.semaphore = acquired;
    wait.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo2 info{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    info.commandBufferInfoCount = 1;
    info.pCommandBufferInfos = &buffer;
    info.signalSemaphoreInfoCount = rendered ? 2 : 1;
    info.pSignalSemaphoreInfos = signal;
    info.waitSemaphoreInfoCount = acquired ? 1 : 0;
    info.pWaitSemaphoreInfos = &wait;
    s.checked_call(fault_site::submit, VK_ERROR_DEVICE_LOST, [&] {
        return vk::checked::vkQueueSubmit2(s.queue, 1, &info, VK_NULL_HANDLE);
    }) ?? vk::as(error::device, "vkQueueSubmit2");
    s.next = t;
    return t;
}

// Moves mip levels [level, level + levels) to `layout`; the default covers every remaining level.
[[=hoshino::hot]] inline void transition(VkCommandBuffer commands, vk::image_slot &image, VkImageLayout layout, unsigned level=0,
                                  bool discard=false, unsigned levels=VK_REMAINING_MIP_LEVELS) noexcept {
    // Reads after reads need no barrier.
    if (image.layout == layout && (layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL || layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL))
        return;
    // A freshly acquired swapchain image starts undefined, but its first write must follow the
    // acquire semaphore's wait at color attachment output.
    const auto from = image.swapchain && image.layout == VK_IMAGE_LAYOUT_UNDEFINED
                          ? vk::usage_of(VK_IMAGE_LAYOUT_PRESENT_SRC_KHR)
                          : vk::usage_of(image.layout);
    const auto to = vk::usage_of(layout);
    VkImageMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    barrier.srcStageMask = from.stage;
    barrier.srcAccessMask = from.access;
    barrier.dstStageMask = to.stage;
    barrier.dstAccessMask = to.access;
    barrier.oldLayout = discard ? VK_IMAGE_LAYOUT_UNDEFINED : image.layout;
    barrier.newLayout = layout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image.image;
    barrier.subresourceRange = {VkImageAspectFlags(image.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), level,
                                levels, 0, 1};
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.imageMemoryBarrierCount = 1;
    dependency.pImageMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(commands, &dependency);
    image.layout = layout;
}
}

namespace aria::vk {
constexpr std::size_t max_images = 8, max_retired = 4;
struct chain {
    VkSwapchainKHR swapchain{};
    std::uint32_t count{};
    std::array<std::uint32_t, max_images> slots{};
    std::array<VkSemaphore, max_images> rendered{};
    std::array<VkFence, max_images> fences{};
    std::array<bool, max_images> fenced{}; // a present carrying fences[i] was accepted; it will signal
    ticket last_ticket{};                  // the last frame rendered to this chain's images
};
}

namespace aria {
struct surface::state {
    device::state *gpu{};
    VkSurfaceKHR surface{};
    surface_config config{};
    vk::chain current{};
    std::array<vk::chain, vk::max_retired> retired{}; // maintenance1: predecessors awaiting their fences
    std::array<VkSemaphore, 3> acquired{};            // per frame slot: the acquire's signal
    // maintenance1: modes this swapchain can switch to, each of present_mode at most once.
    std::inplace_vector<VkPresentModeKHR, std::meta::enumerators_of(^^present_mode).size()> compatible;
    VkSurfaceFormatKHR surface_format{};
    VkExtent2D extent{};
    present_mode mode{}, wanted{};
    std::uint32_t index{};           // the acquired image
    std::uint64_t present_id{}, first_id{}, rebuilds{}, presents{}, suboptimal{}, out_of_date{};
    bool stale = true;               // rebuild before the next acquire
    bool recycles{}, paced{};

    bool supports(VkPresentModeKHR m) noexcept {
        std::array<VkPresentModeKHR, 8> modes{};
        std::uint32_t n = modes.size();
        if (!vk::checked::vkGetPhysicalDeviceSurfacePresentModesKHR(gpu->physical, surface, &n, modes.data()))
            return m == VK_PRESENT_MODE_FIFO_KHR;
        return std::ranges::contains(std::span{modes}.first(n), m);
    }
    void release_chain(vk::chain &c) noexcept {
        for (std::uint32_t i = 0; i < c.count; ++i) {
            gpu->release(vk::kind::image, c.slots[i]);
            if (c.rendered[i])
                vkDestroySemaphore(gpu->handle, c.rendered[i], nullptr);
            if (c.fences[i])
                vkDestroyFence(gpu->handle, c.fences[i], nullptr);
        }
        if (c.swapchain)
            vkDestroySwapchainKHR(gpu->handle, c.swapchain, nullptr);
        c = {};
    }
    ticket completed() noexcept {
        ticket value = 0;
        if (!vk::checked::vkGetSemaphoreCounterValue(gpu->handle, gpu->timeline, &value))
            return 0; // a lost device reports itself on the next submit; keep everything meanwhile
        return value;
    }
    // Maintenance1: a retired swapchain goes once its last frame has finished on the GPU and every
    // accepted present to it has signalled its fence. A present rejected with OUT_OF_DATE carries no
    // fence guarantee, so the timeline covers that frame's semaphore and views instead.
    void collect() noexcept {
        const auto done_ticket = completed();
        for (auto &c : retired) {
            if (!c.swapchain || c.last_ticket > done_ticket)
                continue;
            bool done = true;
            for (std::uint32_t i = 0; i < c.count && done; ++i)
                done = !c.fenced[i] || vkGetFenceStatus(gpu->handle, c.fences[i]) == VK_SUCCESS;
            if (done)
                release_chain(c);
        }
    }
    // The images stop being valid targets at once; their views go with the swapchain.
    void unregister(vk::chain &c) noexcept {
        for (std::uint32_t i = 0; i < c.count; ++i)
            (void)gpu->images.retire(gpu->images.at_slot(c.slots[i]));
    }
    result<std::uint32_t> min_images(VkPresentModeKHR m, const VkSurfaceCapabilitiesKHR &plain) noexcept {
        if (!recycles)
            return plain.minImageCount;
        VkSurfacePresentModeKHR mode_info{VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_KHR};
        mode_info.presentMode = m;
        VkPhysicalDeviceSurfaceInfo2KHR info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR};
        info.pNext = &mode_info;
        info.surface = surface;
        VkSurfaceCapabilities2KHR caps{VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR};
        vk::checked::vkGetPhysicalDeviceSurfaceCapabilities2KHR(gpu->physical, &info, &caps)
            ?? vk::as(error::device, "vkGetPhysicalDeviceSurfaceCapabilities2KHR");
        return caps.surfaceCapabilities.minImageCount;
    }
    // Startup and resizes. Returns false while the window has no area; the old swapchain stays.
    result<bool> rebuild() noexcept {
        gpu->check_fault()??;
        if (gpu->inject(fault_site::rebuild))
            return fail(error::lost, VK_ERROR_DEVICE_LOST, "swapchain rebuild");
        VkSurfaceCapabilitiesKHR caps{};
        vk::checked::vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu->physical, surface, &caps)
            ?? vk::as(error::device, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
        // Win32 reports the client area as currentExtent, 0 x 0 when minimized.
        if (!caps.currentExtent.width || !caps.currentExtent.height)
            return false;
        const auto chosen = wanted; // set_mode and create resolve unsupported modes to FIFO
        const auto vk_mode = vk::to_vk(chosen);
        // Modes this swapchain may switch to at present time without a rebuild.
        compatible.clear();
        if (recycles) {
            VkSurfacePresentModeKHR mode_info{VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_KHR};
            mode_info.presentMode = vk_mode;
            VkPhysicalDeviceSurfaceInfo2KHR info{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR};
            info.pNext = &mode_info;
            info.surface = surface;
            std::array<VkPresentModeKHR, 8> modes{};
            VkSurfacePresentModeCompatibilityKHR compat{VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_COMPATIBILITY_KHR};
            compat.presentModeCount = modes.size();
            compat.pPresentModes = modes.data();
            VkSurfaceCapabilities2KHR caps2{VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR};
            caps2.pNext = &compat;
            vk::checked::vkGetPhysicalDeviceSurfaceCapabilities2KHR(gpu->physical, &info, &caps2)
                ?? vk::as(error::device, "present mode compatibility");
            for (auto m : {present_mode::fifo, present_mode::mailbox, present_mode::immediate})
                if (std::ranges::contains(std::span{modes}.first(compat.presentModeCount), vk::to_vk(m)))
                    compatible.push_back(vk::to_vk(m));
            if (!std::ranges::contains(compatible, vk_mode))
                compatible.push_back(vk_mode);
        }
        std::uint32_t images = std::max(caps.minImageCount + 1, 3u);
        for (auto m : compatible)
            images = std::max(images, min_images(m, caps)??);
        if (caps.maxImageCount)
            images = std::min(images, caps.maxImageCount);

        // Standard WSI cannot tell when the old swapchain's presents finish: wait for the device.
        if (!recycles && current.swapchain)
            vk::checked::vkDeviceWaitIdle(gpu->handle) ?? vk::as(error::device, "vkDeviceWaitIdle");
        if (recycles) {
            collect();
            // Every slot holds a predecessor still presenting: wait for the oldest. Slots fill the
            // first free entry, so age comes from the last frame each chain received.
            if (std::ranges::all_of(retired, [](const auto &c) { return c.swapchain != VK_NULL_HANDLE; })) {
                auto &oldest = *std::ranges::min_element(retired, {}, &vk::chain::last_ticket);
                VkSemaphoreWaitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
                wait.semaphoreCount = 1;
                wait.pSemaphores = &gpu->timeline;
                wait.pValues = &oldest.last_ticket;
                vk::checked::vkWaitSemaphores(gpu->handle, &wait, ~0ull)
                    ?? vk::as(error::device, "vkWaitSemaphores");
                for (std::uint32_t i = 0; i < oldest.count; ++i)
                    if (oldest.fenced[i])
                        vk::checked::vkWaitForFences(gpu->handle, 1, &oldest.fences[i], VK_TRUE, ~0ull)
                            ?? vk::as(error::device, "vkWaitForFences");
                release_chain(oldest);
            }
        }

        VkSwapchainPresentModesCreateInfoKHR modes_info{VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODES_CREATE_INFO_KHR};
        modes_info.presentModeCount = std::uint32_t(compatible.size());
        modes_info.pPresentModes = compatible.data();
        VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        if (recycles)
            info.pNext = &modes_info;
        info.surface = surface;
        info.minImageCount = images;
        info.imageFormat = surface_format.format;
        info.imageColorSpace = surface_format.colorSpace;
        info.imageExtent = caps.currentExtent;
        info.imageArrayLayers = 1;
        // TRANSFER_SRC lets a title copy regions of the frame (backdrops, screenshots).
        const bool copyable = caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (copyable ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0u);
        info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        info.preTransform = caps.currentTransform;
        info.compositeAlpha = caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                                  ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                                  : VkCompositeAlphaFlagBitsKHR(caps.supportedCompositeAlpha & -caps.supportedCompositeAlpha);
        info.presentMode = vk_mode;
        info.clipped = VK_TRUE;
        info.oldSwapchain = current.swapchain;
        vk::chain next{};
        vk::checked::vkCreateSwapchainKHR(gpu->handle, &info, nullptr, &next.swapchain)
            ?? vk::as(error::device, "vkCreateSwapchainKHR");
        // The predecessor is retired either way: destroyed now (standard), or once its presents finish.
        if (current.swapchain) {
            unregister(current);
            if (recycles)
                *std::ranges::find(retired, VkSwapchainKHR{}, &vk::chain::swapchain) = current;
            else
                release_chain(current);
            current = {};
        }
        std::array<VkImage, vk::max_images> handles{};
        std::uint32_t found = handles.size();
        // A failure from here on releases the new swapchain and what was registered for it, so
        // `current` stays empty and the next acquire rebuilds from scratch.
        errdefer { release_chain(next); };
        if (auto r = vk::checked::vkGetSwapchainImagesKHR(gpu->handle, next.swapchain, &found, handles.data());
            !r || *r == VK_INCOMPLETE)
            return fail(error::capacity, 0, "more than 8 swapchain images");
        for (std::uint32_t i = 0; i < found; ++i) {
            const auto slot = vk::available(gpu->images)??;
            vk::image_slot m{};
            m.image = handles[i];
            m.width = caps.currentExtent.width;
            m.height = caps.currentExtent.height;
            m.swapchain = true;
            m.pixels = surface_format.format == VK_FORMAT_B8G8R8A8_SRGB ? format::bgra8_srgb : format::bgra8_unorm;
            m.usage = copyable ? image_usage::color_target | image_usage::copy_source : image_usage::color_target;
            VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            view.image = handles[i];
            view.viewType = VK_IMAGE_VIEW_TYPE_2D;
            view.format = surface_format.format;
            view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vk::checked::vkCreateImageView(gpu->handle, &view, nullptr, &m.view)
                ?? vk::as(error::device, "swapchain image view");
            // count grows as each image is registered, so the rollback releases only those; it owns
            // the view even if sync creation fails.
            next.slots[next.count++] = gpu->images.emplace(m)->slot;
            VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            vk::checked::vkCreateSemaphore(gpu->handle, &semaphore, nullptr, &next.rendered[i])
                ?? vk::as(error::device, "present semaphore");
            if (recycles) {
                VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
                vk::checked::vkCreateFence(gpu->handle, &fence, nullptr, &next.fences[i])
                    ?? vk::as(error::device, "present fence");
            }
        }
        current = next;
        extent = caps.currentExtent;
        mode = chosen;
        first_id = present_id + 1; // ids presented to the predecessor are never waited on
        stale = false;
        ++rebuilds;
        gpu->trace.on_trace({trace_kind::swapchain_rebuilt, std::uint64_t{extent.width} << 32 | extent.height});
        return true;
    }
    bool switchable(present_mode m) const noexcept {
        return recycles && std::ranges::contains(compatible, vk::to_vk(m));
    }
    // The present half of a frame; recorder::~recorder uses it for a dropped swapchain frame.
    result<ticket> present(recorder &r) noexcept;
};
}
