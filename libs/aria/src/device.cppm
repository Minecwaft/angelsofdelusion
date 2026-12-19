export module aria:device;
import std;
import hoshino;
import :types;

export namespace aria {
class device;
template <resource_kind K> class unique_handle;
}

namespace aria::testing {
enum class point { none, flush, submit, present_lost, present_stale, wait, rebuild, acquire };
struct probe {
    point armed{};
    unsigned attempts{}, hits{};
    static void arm(device &, point) noexcept;
    static probe read(const device &) noexcept;
};
}

export namespace aria {
class recorder;
class surface;
class device {
public:
    struct state;
    // Reserve device pools at startup.
    static result<device> open(const device_config &config = {}) noexcept;
    // Lists the physical devices with their capabilities. Fails with busy while a device is open.
    static result<unsigned> enumerate(std::span<device_info> out) noexcept;
    device(device &&) noexcept;
    device &operator=(device &&) noexcept;
    ~device();

    const device_info &info() const noexcept;
    validation_report validation() const noexcept;

    template <class Desc> auto make(const Desc &d) noexcept;
    result<buffer_handle> create(const buffer_desc &) noexcept;
    result<image_handle> create(const image_desc &) noexcept;
    result<pipeline_handle> create(const pipeline_desc &) noexcept;
    result<sampler_handle> create(const sampler_desc &) noexcept;
    // Destruction is deferred until the GPU completes the last submitted ticket. The handle is
    // stale immediately.
    template<resource_kind K> void destroy(handle<K> h) noexcept {
        destroy_slot(K,h.slot,h.generation);
    }
    result<std::uint64_t> address(buffer_handle) noexcept;
    // Indices into the bindless table (set 0): binding 0 holds sampled images, binding 1 storage images and binding 2 samplers.
    result<std::uint32_t> index(image_handle) noexcept;
    result<std::uint32_t> index(sampler_handle) noexcept;
    // Upload outside recording. Direct host copies wait for prior use and return a completed ticket.
    // Staged copies return a submission ticket.
    result<ticket> upload(buffer_handle, std::span<const std::byte>, std::uint64_t destination_offset = 0) noexcept;
    result<ticket> upload(std::span<const image_upload>) noexcept;
    result<ticket> upload(image_handle, std::span<const std::byte> pixels) noexcept;

    // The persistent mapping of an upload or readback buffer. For readback, call after the ticket
    // that wrote it completes; non-coherent memory is invalidated here.
    result<std::span<std::byte>> map(buffer_handle) noexcept;
    // Makes CPU writes to an upload buffer visible to the GPU when its memory is not coherent.
    result<void> flush(buffer_handle) noexcept;

    // Begins the next frame's command buffer: waits for that frame slot's previous ticket,
    // reclaims resources retired before it and resets the slot's command pool.
    result<recorder> record() noexcept;
    result<ticket> submit(recorder &&) noexcept;
    result<void> wait(ticket, std::uint64_t timeout_ns = ~0ull) noexcept;
    result<void> reclaim() noexcept;
    bool recording() const noexcept;
    result<ticket> completed() noexcept;
    ticket submitted() const noexcept;
    frame_costs costs() const noexcept;
    // Read a completed frame before its slot is reused. Does not wait.
    result<double> gpu_nanoseconds(ticket frame) noexcept;

private:
    friend class surface;
    friend struct testing::probe;
    void destroy_slot(resource_kind,std::uint32_t,std::uint32_t) noexcept;
    explicit device(std::unique_ptr<state>) noexcept;
    std::unique_ptr<state> s;
};

// Layouts advance during recording, so submit in order. Dropping a recorder still submits it.
class recorder {
public:
    recorder(recorder &&other) noexcept
        : s(std::exchange(other.s, nullptr)), commands(std::exchange(other.commands, nullptr)), frame(other.frame),
          target(other.target), draw_state(other.draw_state), used(other.used), acquired(std::exchange(other.acquired, nullptr)) {}
    recorder &operator=(recorder &&) = delete;
    ~recorder();

    unsigned frame_index() const noexcept { return frame; }

    inline result<void> begin_rendering(image_handle image, std::array<float, 4> clear, image_handle depth = {},
                                 std::optional<float> depth_clear = 0.f, image_handle resolve = {}) noexcept {
        return begin_pass(image, clear, depth, depth_clear, resolve);
    }
    // A braced RGBA list (including {}) still selects the clearing overload.
    template<class C> requires (std::same_as<C,std::nullopt_t> || std::same_as<C,std::optional<std::array<float,4>>>)
    inline result<void> begin_rendering(image_handle image, C clear, image_handle depth = {},
                                 std::optional<float> depth_clear = 0.f, image_handle resolve = {}) noexcept {
        return begin_pass(image, clear, depth, depth_clear, resolve);
    }
    result<void> bind_index(buffer_handle, index_type, std::uint64_t offset = 0) noexcept;
    // Validate external ranges before submission. Bound slots remain alive
    // until this frame retires, even after their handles have been destroyed.
    inline bool can_draw_indexed(std::uint32_t count,std::uint32_t instances=1,
                          std::uint32_t first=0,std::uint32_t start=0) const noexcept {
        return target && draw_state.indices && draw_state.pipeline &&
               std::uint64_t(first)+count<=draw_state.capacity &&
               (!instances || start<=~0u-(instances-1));
    }
    void draw_indexed(std::uint32_t indices, std::uint32_t instances = 1, std::uint32_t first_index = 0,
                      std::int32_t vertex_offset = 0, std::uint32_t first_instance = 0) noexcept
        pre(can_draw_indexed(indices,instances,first_index,first_instance));
    result<void> set_cull(cull_mode, front_face) noexcept;
    result<void> set_scissor(std::int32_t, std::int32_t, std::uint32_t, std::uint32_t) noexcept;
    result<void> set_topology(topology) noexcept;
    void end_rendering() noexcept;
    // Dynamic depth state for the following draws.
    void set_depth(bool test, bool write, compare op) noexcept;
    result<void> bind(pipeline_handle) noexcept;
    // Vulkan requires a 4-byte aligned range inside the shared layout's push_bytes.
    void push(std::span<const std::byte> bytes, std::uint32_t offset = 0) noexcept
        pre(offset % 4 == 0 && bytes.size() % 4 == 0 && offset <= push_bytes && bytes.size() <= push_bytes - offset);
    // Push a title's own constants. Their layout is the struct's, so shaders declare the same
    // members in the same order with scalar layout.
    template <class T> void push(const T &value, std::uint32_t offset = 0) noexcept {
        static_assert(std::is_trivially_copyable_v<T> && sizeof(T) <= push_bytes, "push constants: 256 bytes");
        push(std::as_bytes(std::span{&value, 1}), offset);
    }
    void draw(std::uint32_t vertices, std::uint32_t instances = 1, std::uint32_t first = 0) noexcept;
    // Bump-allocates from this frame's ring in mappable device memory.
    result<gpu_slice> allocate(std::size_t bytes, std::size_t align = 16) noexcept;
    // allocate, then copy `bytes` into the ring.
    result<gpu_slice> upload(std::span<const std::byte> bytes, std::size_t align = 16) noexcept;
    // Transitions an image for sampling in shaders after rendering to it. Not inside rendering.
    result<void> sample(image_handle) noexcept;
    // Copies a whole image into a buffer, tightly packed, and makes it visible to host reads once
    // the submission completes. Not inside rendering.
    result<void> copy(image_handle from, buffer_handle to) noexcept;
    result<void> copy(image_handle from, image_handle to, std::span<const image_copy>) noexcept;
    result<void> copy(image_handle from,image_handle to,image_copy region) noexcept {
        return copy(from,to,std::span<const image_copy>(&region,1u));
    }

private:
    friend class device;
    friend class surface;
    friend struct device::state;
    recorder(device::state *state, void *buffer, unsigned slot) noexcept : s(state), commands(buffer), frame(slot) {}
    device::state *s{};
    void *commands{}; // VkCommandBuffer
    unsigned frame{};
    result<void> begin_pass(image_handle, std::optional<std::array<float,4>>, image_handle,
                            std::optional<float>, image_handle) noexcept;
    image_handle target{};
    struct raster {
        pipeline_handle pipeline{};
        buffer_handle indices{};
        std::uint64_t capacity{};
        std::uint32_t width{}, height{};
        format color{};
        bool depth{};
        unsigned samples{1};
        topology primitive=topology::triangle_list;
        bool test{},write{};
        compare comparison=compare::always;
        cull_mode culling{};
        front_face winding{};
    } draw_state{};
    std::size_t used{};      // bytes taken from this frame's ring
    void *acquired{};        // the surface whose image this command buffer renders, if any
};
template <resource_kind K> class unique_handle {
    device *gpu_{};
    handle<K> id_{};
public:
    unique_handle() = default;
    unique_handle(device &gpu, handle<K> id) noexcept : gpu_(&gpu), id_(id) {}
    unique_handle(const unique_handle &) = delete;
    unique_handle &operator=(const unique_handle &) = delete;
    unique_handle(unique_handle &&other) noexcept
        : gpu_(std::exchange(other.gpu_, nullptr)), id_(std::exchange(other.id_, {})) {}
    unique_handle &operator=(unique_handle &&other) noexcept {
        if (this != &other) {
            reset();
            gpu_ = std::exchange(other.gpu_, nullptr);
            id_ = std::exchange(other.id_, {});
        }
        return *this;
    }
    ~unique_handle() { reset(); }

    void reset(handle<K> next = {}) noexcept pre(!next || gpu_) {
        if (id_ == next) return;
        if (id_) gpu_->destroy(id_);
        id_ = next;
    }
    handle<K> release() noexcept { return std::exchange(id_, {}); }
    handle<K> get() const noexcept { return id_; }
    operator handle<K>() const noexcept { return id_; }
    explicit operator bool() const noexcept { return bool(id_); }
};

using unique_buffer = unique_handle<resource_kind::buffer>;
using unique_image = unique_handle<resource_kind::image>;
using unique_pipeline = unique_handle<resource_kind::pipeline>;
using unique_sampler = unique_handle<resource_kind::sampler>;
template <class Desc> auto device::make(const Desc &d) noexcept {
    auto h = create(d);
    using H = typename decltype(h)::value_type;
    return h.transform([this](H id) noexcept { return unique_handle<H::tag::kind>{*this, id}; });
}
}
