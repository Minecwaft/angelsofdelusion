export module aria:types;
import std;
import hoshino;

export namespace aria {
enum class error {
    loader,      // vulkan-1.dll is missing or exports no usable entry point
    instance,    // instance creation failed, or a requested layer is missing
    no_device,   // no physical device meets the contract
    contract,    // the selected device lacks a required feature
    device,      // a Vulkan call failed
    memory,      // VMA could not allocate
    capacity,    // a fixed pool is full
    stale,       // a handle's generation no longer matches its slot
    argument,    // an invalid description
    shader,      // SPIR-V is malformed
    busy,        // another device is open, or a recorder is already active
    timeout,
    lost         // VK_ERROR_DEVICE_LOST
};
using failure = hoshino::failure<error, int>;
template <class T> using result = hoshino::result<T, failure>;
inline auto fail(error e, int native = 0, std::string_view where = {}) noexcept {
    return std::unexpected(failure{e, native, where});
}

// Generational handles. Slot 0 generation 0 is never issued, so a value-initialized handle is null.
enum class resource_kind : std::uint8_t { buffer, image, pipeline, sampler };
template<resource_kind K> struct kind_tag { static constexpr resource_kind kind = K; };
template<resource_kind K> using handle = hoshino::handle<kind_tag<K>>;
using buffer_handle=handle<resource_kind::buffer>;
using image_handle=handle<resource_kind::image>;
using pipeline_handle=handle<resource_kind::pipeline>;
using sampler_handle=handle<resource_kind::sampler>;
// A timeline value: submission n signals n. Ticket 0 is complete before the first submission.
using ticket = std::uint64_t;

enum class format : std::uint8_t { rgba8_unorm, bgra8_unorm, rgba8_srgb, bgra8_srgb, d32_sfloat };
constexpr std::uint32_t bytes_per_pixel(format) noexcept { return 4; }
constexpr bool is_depth(format f) noexcept { return f == format::d32_sfloat; }

// Each class draws from its own VMA pool, reserved at device::open and never grown.
enum class memory_use : std::uint8_t {
    device,   // device-local, not mapped
    upload,   // host memory, written sequentially by the CPU: staging for copies
    readback, // host memory, cached, read by the CPU after the GPU finishes
    stream,   // device-local and mapped (the BAR or ReBAR window): written by the CPU, read by shaders
};
namespace buffer_usage {
inline constexpr unsigned copy_source = 1, copy_dest = 2, storage = 4, index = 8, indirect = 16, uniform = 32;
}
namespace image_usage {
inline constexpr unsigned color_target = 1, sampled = 2, storage = 4, copy_source = 8, copy_dest = 16,
                          depth_target = 32; // depth_target needs a depth format
}
struct buffer_desc {
    std::uint64_t bytes{};
    unsigned usage{};
    memory_use memory = memory_use::device;
};
struct image_desc {
    std::uint32_t width{}, height{};
    format pixels = format::rgba8_unorm;
    unsigned usage{};
    unsigned mips{1}; // sampled uploads generate levels 1..mips-1
    unsigned samples{1}; // multisampled images are attachment-only
    bool dedicated{}; // cold, independently sized render targets
};
enum class filter : std::uint8_t { nearest, linear };
enum class address : std::uint8_t { repeat, clamp };
struct sampler_desc {
    filter magnify = filter::linear, minify = filter::linear;
    address wrap = address::repeat;
    unsigned anisotropy{1}; // clamped to the enabled device limit
};
struct image_upload { image_handle image; std::span<const std::byte> pixels; bool pre_mipped=false; };
struct mip_level { unsigned width,height; std::size_t offset,bytes; };
struct mip_layout {
    std::array<mip_level,32> levels{};
    std::size_t bytes{};
};
constexpr mip_layout rgba8_mips(unsigned w,unsigned h,unsigned count) noexcept {
    mip_layout result;
    if(!w || !h || count>std::bit_width(std::max(w,h))) return {};
    for(unsigned i=0;i<count;++i) {
        if(std::size_t(w)*h>(std::numeric_limits<std::size_t>::max()-result.bytes)/4) return {};
        auto bytes=std::size_t(w)*h*4;
        result.levels[i]={w,h,result.bytes,bytes};
        result.bytes+=bytes;
        w=std::max(1u,w/2);
        h=std::max(1u,h/2);
    }
    return result;
}
// Rectangular chains eventually reduce only one axis. Replicating the
// other axis gives the same rounded average for a pair as for a full box.
constexpr void reduce_unorm_reference(const std::byte *src,std::byte *dst,unsigned w,unsigned h) noexcept {
    const unsigned width=std::max(1u,w/2),height=std::max(1u,h/2);
    const unsigned right=w>1?4:0,below=h>1?w*4:0;
    for(unsigned y=0;y<height;++y)
        for(unsigned x=0;x<width;++x) {
            auto p=src+(std::size_t(y)*w+x)*8;
            for(unsigned c=0;c<4;++c) {
                unsigned sum=std::to_integer<unsigned>(p[c])+std::to_integer<unsigned>(p[c+right])+
                             std::to_integer<unsigned>(p[c+below])+std::to_integer<unsigned>(p[c+below+right]);
                *dst++=std::byte((sum+2)/4);
            }
        }
}
constexpr void reduce_unorm(const std::byte *src,std::byte *dst,unsigned w,unsigned h) noexcept {
    if consteval { return reduce_unorm_reference(src,dst,w,h); }
    if(w<16) return reduce_unorm_reference(src,dst,w,h);
    using pairs=std::simd::vec<std::uint64_t,8>;
    using pixels=std::simd::vec<unsigned,8>;
    using row=std::simd::vec<unsigned char,64>;
    using output=std::simd::vec<unsigned char,32>;
    // One lane holds two adjacent RGBA pixels. Accumulate R/B and G/A
    // separately in 16-bit fields so no channel can carry into another.
    auto load=[](const std::byte *p,unsigned n) {
        return std::bit_cast<pairs>(std::simd::partial_load<row>(reinterpret_cast<const unsigned char *>(p),n*8));
    };
    auto average=[](pairs a,pairs b) {
        const pairs mask(0x00ff00ff00ff00ffull);
        auto vertical=(a&mask)+(b&mask);
        return ((vertical+(vertical>>32)+pairs(0x00020002u))>>2)&mask;
    };
    for(unsigned y=0;y<std::max(1u,h/2);++y)
        for(unsigned x=0;x<w/2;x+=8) {
            unsigned count=std::min(8u,w/2-x);
            auto p=src+(std::size_t(y)*w+x)*8;
            auto a=load(p,count),b=load(p+(h>1?w*4:0),count);
            auto reduced=average(a,b)|(average(a>>8,b>>8)<<8);
            pixels result([&](auto i){return unsigned(reduced[i]);});
            std::simd::partial_store(std::bit_cast<output>(result),reinterpret_cast<unsigned char *>(dst),count*4);
            dst+=count*4;
        }
}
static_assert([]{
    std::array<std::byte,32> base{};
    base[0]=base[4]=base[16]=base[20]=std::byte{255};
    base[7]=std::byte{10};
    std::array<std::byte,8> pair{};
    std::array<std::byte,4> last{};
    reduce_unorm(base.data(),pair.data(),4,2);
    reduce_unorm(pair.data(),last.data(),2,1);
    return pair[0]==std::byte{255} && pair[3]==std::byte{3} &&
           last[0]==std::byte{128} && last[3]==std::byte{2};
}());


// A rectangle copied between images: (x, y) in the source to (to_x, to_y) in the destination.
struct image_copy {
    std::uint32_t x{}, y{}, width{}, height{}, to_x{}, to_y{};
};
// Per-frame ring memory: a GPU address for shaders (buffer_reference) and the mapped bytes.
struct gpu_slice {
    std::uint64_t address{};
    std::span<std::byte> bytes{};
};
inline constexpr std::uint32_t push_bytes = 256;
enum class index_type : std::uint8_t { u16, u32 };
enum class cull_mode : std::uint8_t { none, front, back, front_and_back };
enum class front_face : std::uint8_t { counter_clockwise, clockwise };
enum class topology : std::uint8_t { triangle_list, triangle_strip, line_list, line_strip, point_list };
constexpr unsigned primitive_class(topology t) noexcept { return unsigned(t) / 2; }
struct pipeline_desc {
    std::span<const std::uint32_t> vertex, fragment; // SPIR-V words
    format color = format::rgba8_unorm;
    std::optional<format> depth{}; // the depth attachment's format, when the pipeline renders with one
    bool blend{}; // premultiplied-alpha blending on the color target
    topology primitive = topology::triangle_list;
    unsigned samples{1};
    bool sample_shading{};
};
// Depth comparison, in Vulkan's order.
enum class compare : std::uint8_t { never, less, equal, less_or_equal, greater, not_equal, greater_or_equal, always };

// Events for hoshino::trace_ref sinks (doro::trace<aria::trace_event>()); `value` by kind is noted after each description.
enum class trace_kind : std::uint8_t {
    validation_error [[=hoshino::trace_info{hoshino::trace_level::error,
                                           "the validation layer reported an error"}]], // message id number
    validation_warning [[=hoshino::trace_info{hoshino::trace_level::warning,
                                             "the validation layer reported a warning"}]], // message id number
    swapchain_rebuilt [[=hoshino::trace_info{hoshino::trace_level::info,
                                            "the swapchain was rebuilt"}]], // width << 32 | height
    out_of_date [[=hoshino::trace_info{hoshino::trace_level::debug,
                                      "acquire or present reported the swapchain out of date"}]], // 0
};
struct trace_event {
    trace_kind kind;
    std::uint64_t value;
};
using trace_ref = hoshino::trace_ref<trace_event>;

// Per-record CPU durations in QPC ticks. Enabled only by a profiling client.
struct frame_costs {
    std::uint64_t slot{}, pace{}, rebuild{}, acquire{}, submit{}, present{};
};
struct device_config {
    std::string_view prefer{};    // pick the eligible device whose name contains this text
    bool validation{};            // VK_LAYER_KHRONOS_validation with synchronization validation
    // Also enable Win32 surfaces and require VK_KHR_swapchain. Swapchain maintenance1, present id
    // and present wait are enabled when the device offers them (see surface).
    bool presentation{};
    unsigned frames_in_flight = 2; // 2 or 3 command pools cycled by record()
    unsigned buffers = 1024, images = 1024, pipelines = 256, samplers = 64;
    // Pool reservations, one VMA block each, made at open. A class with 0 bytes cannot be allocated.
    std::uint64_t image_bytes = 256ull << 20, buffer_bytes = 64ull << 20, upload_bytes = 32ull << 20,
                  readback_bytes = 16ull << 20, stream_bytes = 16ull << 20;
    std::uint64_t ring_bytes = 4ull << 20;     // per frame in flight, in mappable device memory
    std::uint64_t staging_bytes = 16ull << 20; // image uploads without host image copy
    trace_ref trace{}; // validation messages and swapchain rebuilds
    bool measure_cpu{}, measure_gpu{}, optional_gpu_timing{};
};

constexpr std::uint32_t api_version(std::uint32_t major, std::uint32_t minor) noexcept {
    return major << 22 | minor << 12;
}
struct vk_feature {
    unsigned minor;
    std::string_view name;
    bool optional;
    consteval vk_feature(unsigned version, std::string_view field, bool opt=false)
        : minor(version), name(std::define_static_string(field)), optional(opt) {}
};
struct capabilities {
    std::uint32_t api{};
    bool discrete{}, graphics_queue{};
    // Vulkan 1.2-1.4 core features the contract requires.
    [[=vk_feature{3,"dynamicRendering"}]] bool dynamic_rendering{};
    [[=vk_feature{3,"synchronization2"}]] bool synchronization2{};
    [[=vk_feature{2,"timelineSemaphore"}]] bool timeline{};
    [[=vk_feature{2,"bufferDeviceAddress"}]] bool device_address{};
    [[=vk_feature{2,"descriptorIndexing"}, =vk_feature{2,"runtimeDescriptorArray"},
      =vk_feature{2,"descriptorBindingPartiallyBound"},
      =vk_feature{2,"descriptorBindingSampledImageUpdateAfterBind"},
      =vk_feature{2,"descriptorBindingStorageImageUpdateAfterBind"},
      =vk_feature{2,"shaderSampledImageArrayNonUniformIndexing"}]] bool descriptor_indexing{};
    [[=vk_feature{2,"scalarBlockLayout"}]] bool scalar_layout{};
    [[=vk_feature{4,"maintenance5"}]] bool maintenance5{};
    [[=vk_feature{4,"pushDescriptor"}]] bool push_descriptor{};
    [[=vk_feature{0,"shaderInt64"}]] bool int64{};
    // Optional: reported, enabled when present. After device::open, host_image_copy reports whether
    // Aria uses it, which needs host-transfer images to have a memory type.
    [[=vk_feature{4,"hostImageCopy",true}]] bool host_image_copy{};
    // Presentation: swapchain is required with device_config::presentation; the rest are optional
    // and, after device::open with presentation, report whether Aria enabled them.
    bool swapchain{}, swapchain_maintenance1{}, present_id{}, present_wait{};
    std::uint64_t device_local_bytes{}; // the largest device-local heap
    std::uint64_t mappable_vram_bytes{}; // the largest heap with a device-local, host-visible type
    std::uint32_t max_push_bytes{};
    float max_anisotropy{1};
    unsigned color_samples{1}, depth_samples{1}; // supported count bits
    [[=vk_feature{0,"sampleRateShading",true}]] bool sample_shading{};
    constexpr bool supports_samples(unsigned count,bool depth=true) const noexcept {
        return (count==1 || count==2 || count==4) && (count&color_samples) && (!depth || (count&depth_samples));
    }
};
// Resizable BAR (or unified memory): more device memory is mappable than the legacy 256 MiB window.
constexpr bool rebar(const capabilities &c) noexcept { return c.mappable_vram_bytes > (256ull << 20); }

// The Vulkan 1.4 contract. The failure names the first missing requirement.
constexpr result<void> meets_contract(const capabilities &c, bool presentation = false) noexcept {
    if (c.api < api_version(1, 4))
        return fail(error::contract, 0, "Vulkan 1.4");
    if (!c.graphics_queue) return fail(error::contract,0,"graphics queue");
    template for (constexpr auto field : std::meta::members_with<vk_feature>(^^capabilities)) {
        constexpr auto feature=std::meta::extract<vk_feature>(
            std::meta::annotations_of_with_type(field,^^vk_feature).front());
        if constexpr (!feature.optional)
            if (!c.[:field:]) return fail(error::contract,0,std::define_static_string(feature.name));
    }
    if (c.max_push_bytes < push_bytes)
        return fail(error::contract, 0, "256 push-constant bytes");
    if (presentation && !c.swapchain) return fail(error::contract,0,"VK_KHR_swapchain");
    return {};
}
// Higher is better; -1 is ineligible. Discrete GPUs first, then mappable VRAM, then total VRAM.
constexpr std::int64_t rank(const capabilities &c, bool presentation = false) noexcept {
    if (!meets_contract(c, presentation))
        return -1;
    return (c.discrete ? 1ll << 62 : 0) + (rebar(c) ? 1ll << 61 : 0) +
           std::int64_t(std::min<std::uint64_t>(c.device_local_bytes >> 20, 1ull << 40));
}

struct device_info {
    std::array<char, 256> name{};
    std::uint32_t vendor{}, id{}, driver{};
    capabilities caps{};
    std::string_view label() const noexcept { return {name.data(), std::strlen(name.data())}; }
};
struct validation_report {
    std::uint64_t errors{}, warnings{}, notices{};
    std::array<char, 512> first{}; // the first validation error or warning, truncated
};
template <std::size_t N>
consteval std::array<std::uint32_t, N / 4> spirv(const unsigned char (&raw)[N]) noexcept {
    static_assert(N >= 20 && N % 4 == 0, "aria::spirv: invalid SPIR-V byte length");
    auto words = std::bit_cast<std::array<std::uint32_t, N / 4>>(raw);
    if (words[0] != 0x07230203u) throw "aria::spirv: bad SPIR-V magic";
    return words;
}
}
