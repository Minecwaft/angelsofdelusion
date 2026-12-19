import std;
import aria;
import madi.bench;
import reisa;
import aria_extraction;

namespace bench {
using namespace aria;
// Startup-only: the process's one device.
device &gpu() {
    static auto opened = device::open({.ring_bytes = 8ull << 20});
    if (!opened) {
        std::println("aria_bench: no device ({})", opened.error().where);
        std::exit(1);
    }
    return *opened;
}
template <memory_use Where, std::size_t Bytes = (1u << 20)> struct target {
    std::vector<std::byte> source = std::vector<std::byte>(Bytes);
    std::span<std::byte> destination;
    target() {
        for (std::size_t i = 0; i < source.size(); ++i)
            source[i] = std::byte(i * 131 >> 3);
        auto buffer = gpu().create(buffer_desc{source.size(), buffer_usage::storage, Where});
        if (!buffer || !gpu().map(*buffer)) {
            std::println("aria_bench: cannot map {} memory", Where == memory_use::stream ? "stream" : "upload");
            std::exit(1);
        }
        destination = *gpu().map(*buffer);
    }
};
using stream = target<memory_use::stream>;
using staging = target<memory_use::upload>;
using stream64k = target<memory_use::stream, 64u << 10>;

[[=madi::bench::Benchmark{"upload", "memcpy-stream"}]] void memcpy_stream(stream &f) {
    std::memcpy(f.destination.data(), f.source.data(), f.source.size());
    madi::bench::do_not_optimize!(f.destination);
}
[[=madi::bench::Benchmark{"upload", "memcpy-stream-64k"}]] void memcpy_stream_small(stream64k &f) {
    std::memcpy(f.destination.data(), f.source.data(), f.source.size());
    madi::bench::do_not_optimize!(f.destination);
}
[[=madi::bench::Benchmark{"upload", "memcpy-staging"}]] void memcpy_staging(staging &f) {
    std::memcpy(f.destination.data(), f.source.data(), f.source.size());
    madi::bench::do_not_optimize!(f.destination);
}

alignas(4) constexpr unsigned char vertex_spirv[]{
#embed "rect.vert.spv"
};
alignas(4) constexpr unsigned char fragment_spirv[]{
#embed "rect.frag.spv"
};
template <std::size_t N> std::array<std::uint32_t, N / 4> words(const unsigned char (&bytes)[N]) {
    std::array<std::uint32_t, N / 4> out{};
    std::memcpy(out.data(), bytes, out.size() * 4);
    return out;
}
struct frame {
    image_handle color;
    pipeline_handle pipeline;
    frame() {
        const auto vertex = words(vertex_spirv);
        const auto fragment = words(fragment_spirv);
        auto image = gpu().create(image_desc{256, 256, format::rgba8_unorm, image_usage::color_target});
        auto made = gpu().create(pipeline_desc{vertex, fragment, format::rgba8_unorm});
        if (!image || !made)
            std::exit(1);
        color = *image;
        pipeline = *made;
    }
};
struct constants {
    std::array<float, 16> values;
};
[[=madi::bench::Benchmark{"record", "1000-draws"}]] void thousand(frame &f) {
    auto commands = gpu().record();
    if (!commands)
        std::exit(1);
    (void)commands->begin_rendering(f.color, {0, 0, 0, 1});
    (void)commands->bind(f.pipeline);
    constants push{}; // rect.vert reads rect, color and extent from the first 40 bytes
    for (unsigned i = 0; i < 1000; ++i) {
        push.values[0] = float(i);
        commands->push(push);
        commands->draw(3);
    }
    commands->end_rendering();
    auto done = gpu().submit(std::move(*commands));
    madi::bench::do_not_optimize!(done);
}

template <unsigned N> struct data {
    reisa::result<extraction::world> world = extraction::make_world(N);
    std::vector<extraction::instance> memory = std::vector<extraction::instance>(N);
    data() {
        if (world)
            extraction::advance(*world, 1);
    }
};
template <class T>
[[=madi::bench::Benchmark{"scene", "scalar"},
  = madi::bench::types{^^data<1024>, ^^data<10000>, ^^data<16384>, ^^data<65536>}]] void extract(T &d) {
    if (!d.world)
        std::terminate();
    auto b = extraction::extract_scalar(*d.world, .5f, std::as_writable_bytes(std::span(d.memory)));
    madi::bench::do_not_optimize!(b);
    madi::bench::do_not_optimize!(d.memory.data());
}
template <class T>
[[=madi::bench::Benchmark{"scene", "avx512"},
  = madi::bench::types{^^data<1024>, ^^data<10000>, ^^data<16384>, ^^data<65536>}]] void packed(T &d) {
    if (!d.world)
        std::terminate();
    auto b = extraction::extract(*d.world, .5f, std::as_writable_bytes(std::span(d.memory)));
    madi::bench::do_not_optimize!(b);
    madi::bench::do_not_optimize!(d.memory.data());
}
// One real ring reservation per fixture, held until all timed writes complete.
// Queue submission and completion stay outside the timed interval.
template <unsigned N> struct mapped {
    reisa::result<extraction::world> world = extraction::make_world(N);
    aria::result<aria::recorder> cmd = gpu().record();
    std::span<std::byte> bytes;
    mapped() {
        if (!world || !cmd)
            std::exit(1);
        extraction::advance(*world, 1);
        auto slice = cmd->allocate(N * sizeof(extraction::instance), 64);
        if (!slice || slice->address % 64 || reinterpret_cast<std::uintptr_t>(slice->bytes.data()) % 64)
            std::exit(1);
        bytes = slice->bytes;
    }
    ~mapped() {
        auto ticket = gpu().submit(std::move(*cmd));
        if (!ticket || !gpu().wait(*ticket))
            std::exit(1);
    }
};
template <class T>
[[=madi::bench::Benchmark{"ring", "scalar"},
  = madi::bench::types{^^mapped<1024>, ^^mapped<10000>, ^^mapped<16384>, ^^mapped<65536>}]] void scalar(T &d) {
    auto b = extraction::extract_scalar(*d.world, .5f, d.bytes);
    madi::bench::do_not_optimize!(b);
}
template <class T>
[[=madi::bench::Benchmark{"ring", "avx512"},
  = madi::bench::types{^^mapped<1024>, ^^mapped<10000>, ^^mapped<16384>, ^^mapped<65536>}]] void avx512(T &d) {
    auto b = extraction::extract(*d.world, .5f, d.bytes);
    madi::bench::do_not_optimize!(b);
}
}

consteval {
    madi::bench::build_runner();
}
