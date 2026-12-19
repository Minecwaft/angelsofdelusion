import std;
import hoshino;
import nangong;
import aria;

namespace demo {
using namespace aria;
alignas(4) constexpr unsigned char vertex_spirv[]{
#embed "cube.vert.spv"
};
alignas(4) constexpr unsigned char fragment_spirv[]{
#embed "cube.frag.spv"
};
template <std::size_t N> std::array<std::uint32_t, N / 4> words(const unsigned char (&bytes)[N]) {
    std::array<std::uint32_t, N / 4> out{};
    std::memcpy(out.data(), bytes, out.size() * 4);
    return out;
}

// rio::telemetry's histogram shape with 50 us bins up to 100 ms, for frame-scale intervals.
struct histogram {
    std::array<unsigned, 2001> bins{};
    std::uint64_t count{}, minimum = ~std::uint64_t{}, maximum{};
    void record(std::uint64_t ns) noexcept {
        ++bins[std::min<std::uint64_t>(2000, ns / 50'000)];
        ++count;
        minimum = std::min(minimum, ns);
        maximum = std::max(maximum, ns);
    }
    double percentile(unsigned p) const noexcept { // milliseconds
        std::uint64_t n = 0;
        for (unsigned i = 0; i < bins.size(); ++i) {
            n += bins[i];
            if (n * 100 >= count * p)
                return i * .05;
        }
        return 0;
    }
    void print(std::string_view name) const {
        if (!count)
            return;
        std::println("{:<22} p50 {:7.2f} ms  p99 {:7.2f} ms  max {:7.2f} ms  ({} samples)", name, percentile(50),
                     percentile(99), maximum / 1e6, count);
    }
};

using mat4 = std::array<float, 16>; // column-major, as GLSL reads it
mat4 multiply(const mat4 &a, const mat4 &b) {
    mat4 r{};
    for (int c = 0; c < 4; ++c)
        for (int row = 0; row < 4; ++row)
            for (int k = 0; k < 4; ++k)
                r[c * 4 + row] += a[k * 4 + row] * b[c * 4 + k];
    return r;
}
// Vulkan clip space: y points down, depth 0 at the near plane and 1 at the far plane.
mat4 perspective(float fov_y, float aspect, float near, float far) {
    const float f = 1.f / std::tan(fov_y / 2);
    mat4 m{};
    m[0] = f / aspect;
    m[5] = -f;
    m[10] = far / (near - far);
    m[11] = -1;
    m[14] = near * far / (near - far);
    return m;
}
mat4 rotation(float yaw, float pitch, float distance) {
    const float cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
    // Rotate about y, then x, then move away from the camera.
    return {cy, sp * sy, -cp * sy, 0, 0, cp, sp, 0, sy, -sp * cy, cp * cy, 0, 0, 0, -distance, 1};
}

struct vertex {
    std::array<float, 3> position;
    std::array<float, 2> uv;
};
static_assert(sizeof(vertex) == 20);
std::array<vertex, 36> cube() {
    // Each face: four corners (two triangles), with the full texture across it.
    constexpr std::array<std::array<std::array<float, 3>, 4>, 6> faces{{
        {{{-1, -1, 1}, {1, -1, 1}, {1, 1, 1}, {-1, 1, 1}}},
        {{{1, -1, -1}, {-1, -1, -1}, {-1, 1, -1}, {1, 1, -1}}},
        {{{-1, -1, -1}, {-1, -1, 1}, {-1, 1, 1}, {-1, 1, -1}}},
        {{{1, -1, 1}, {1, -1, -1}, {1, 1, -1}, {1, 1, 1}}},
        {{{-1, 1, 1}, {1, 1, 1}, {1, 1, -1}, {-1, 1, -1}}},
        {{{-1, -1, -1}, {1, -1, -1}, {1, -1, 1}, {-1, -1, 1}}},
    }};
    constexpr std::array<std::array<float, 2>, 4> uv{{{0, 1}, {1, 1}, {1, 0}, {0, 0}}};
    constexpr int order[]{0, 1, 2, 0, 2, 3};
    std::array<vertex, 36> out{};
    for (int f = 0; f < 6; ++f)
        for (int i = 0; i < 6; ++i)
            out[f * 6 + i] = {faces[f][order[i]], uv[order[i]]};
    return out;
}
struct constants {
    mat4 transform;
    std::uint64_t vertices;
    std::uint32_t texture, sampler;
};
static_assert(sizeof(constants) == 80);

// Window events arrive synchronously from window::pump on this thread.
struct app {
    nangong::input<> *keys{};
    surface *view{};
    bool quit{};
    void receive(this app &a, const nangong::report &r) noexcept {
        using nangong::kind;
        if (r.type == kind::close)
            a.quit = true;
        else if (r.type == kind::focus && r.x == 0 && a.keys)
            a.keys->release_held(); // keys released while unfocused must not stay held
        else if (r.type == kind::resize && a.view)
            a.view->resized();
    }
};

struct options {
    std::string_view prefer{};
    bool validation = true, mailbox{};
    std::uint64_t frames = ~0ull;
    bool exercise{};
};

int run(const options &opt) {
    auto opened = device::open({.prefer = opt.prefer, .validation = opt.validation, .presentation = true});
    if (!opened) {
        std::println("device::open: {} (VkResult {})", opened.error().where, opened.error().native);
        return 1;
    }
    auto &gpu = *opened;
    const auto &caps = gpu.info().caps;
    std::println("{}: swapchain maintenance1 {}, present id {}, present wait {}", gpu.info().label(),
                 caps.swapchain_maintenance1, caps.present_id, caps.present_wait);

    app state{};
    nangong::input<> keys(hoshino::clock::origin(), {}, false, true); // the shared process timeline
    state.keys = &keys;
    nangong::window window;
    if (!window.open(L"aria surface demo", 1280, 720, nangong::sink::bind(state))) {
        std::println("window::open failed");
        return 1;
    }
    if (!keys.start()) {
        std::println("raw input capture failed");
        return 1;
    }
    auto made = surface::create(gpu, window.surface(),
                                {.mode = opt.mailbox ? present_mode::mailbox : present_mode::fifo});
    if (!made) {
        std::println("surface::create: {} (VkResult {})", made.error().where, made.error().native);
        return 1;
    }
    auto &view = *made;
    state.view = &view;

    // Startup resources: the texture, sampler, pipeline; the depth target follows the window size.
    const auto vertex_code = words(vertex_spirv);
    const auto fragment_code = words(fragment_spirv);
    const auto pixels = view.status().pixels;
    auto pipeline = gpu.create(pipeline_desc{vertex_code, fragment_code, pixels, format::d32_sfloat});
    auto texture = gpu.create(image_desc{64, 64, format::rgba8_srgb, image_usage::sampled | image_usage::copy_dest});
    auto sampler = gpu.create(sampler_desc{filter::nearest, filter::nearest, address::repeat});
    if (!pipeline || !texture || !sampler) {
        std::println("startup resources failed");
        return 1;
    }
    std::array<std::array<std::uint8_t, 4>, 64 * 64> checker{};
    for (int i = 0; i < 64 * 64; ++i)
        checker[i] = ((i % 64) / 8 + (i / 64) / 8) % 2 ? std::array<std::uint8_t, 4>{230, 120, 40, 255}
                                                       : std::array<std::uint8_t, 4>{30, 30, 40, 255};
    if (!gpu.upload(*texture, std::as_bytes(std::span{checker}))) {
        std::println("texture upload failed");
        return 1;
    }
    const auto texture_index = *gpu.index(*texture), sampler_index = *gpu.index(*sampler);
    const auto vertices = cube();
    image_handle depth{};
    std::uint32_t depth_w = 0, depth_h = 0;

    histogram recording, interval;
    const auto frequency = hoshino::clock::qpc_frequency();
    auto ns = [&](std::uint64_t ticks) { return ticks * 1'000'000'000 / frequency; };
    const auto start = hoshino::clock::qpc();
    std::uint64_t previous_present = 0, frames = 0;
    bool borderless = false;
    present_mode mode = opt.mailbox ? present_mode::mailbox : present_mode::fifo;
    std::uint64_t report_mode_at = ~0ull; // the frame after a toggle, once a present has applied it
    auto name = [](present_mode m) {
        return m == present_mode::fifo ? "FIFO" : m == present_mode::mailbox ? "MAILBOX" : "IMMEDIATE";
    };

    std::uint64_t modal_frames = 0;
    auto frame = [&]() -> int {
        // Keys from Nangong's interface queue: a press is a key report without the break flag. The
        // drain is hot, so the visitor only notes presses; the work follows.
        bool escape = false, toggle_mode = false, toggle_window = false;
        (void)keys.ui.through(~0ull, [&](const nangong::observation &e) noexcept -> nangong::result<void> {
            if (e.type == nangong::kind::key && !(e.flags & 1)) {
                escape |= e.usage == 0x1B;
                toggle_mode |= e.usage == 'M';
                toggle_window |= e.usage == 'B';
            }
            return {};
        });
        // --exercise drives the same actions on a schedule.
        bool resize = false, minimize = false, restore = false;
        if (opt.exercise) {
            toggle_mode |= frames == 60 || frames == 120;
            resize = frames == 180;
            minimize = frames == 240;
            restore = frames == 300;
            toggle_window |= frames == 360 || frames == 420;
        }
        if (resize) {
            std::array<nangong::display, 8> list{};
            if (auto n = nangong::displays(list); n && *n) {
                auto d = list[0];
                d.x += 100;
                d.y += 100;
                d.width = 960;
                d.height = 540;
                (void)window.configure(nangong::mode::windowed, d);
                view.resized();
            }
        }
        if (minimize)
            window.minimize();
        if (restore)
            window.restore();
        state.quit |= escape;
        if (toggle_mode) {
            mode = mode == present_mode::fifo ? present_mode::mailbox : present_mode::fifo;
            view.set_mode(mode);
            report_mode_at = frames + 2;
        }
        if (frames == report_mode_at)
            std::println("asked for {}: {} in effect after {} swapchain builds", name(mode), name(view.status().mode),
                         view.status().rebuilds);
        {
            if (toggle_window) {
                std::array<nangong::display, 8> list{};
                if (auto n = nangong::displays(list); n && *n) {
                    auto d = list[0];
                    if (borderless) {
                        d.x += 100;
                        d.y += 100;
                        d.width = 1280;
                        d.height = 720;
                    }
                    borderless = !borderless;
                    (void)window.configure(borderless ? nangong::mode::borderless
                                                      : nangong::mode::windowed,
                                           d);
                    view.resized();
                }
            }
        }

        const auto begin = hoshino::clock::qpc();
        auto commands = gpu.record();
        if (!commands) {
            std::println("record: {}", commands.error().where);
            return 1;
        }
        auto image = view.acquire(*commands);
        if (!image) {
            std::println("acquire: {} (VkResult {})", image.error().where, image.error().native);
            return 1;
        }
        if (*image) {
            const auto status = view.status();
            if (status.width != depth_w || status.height != depth_h) { // resize: a new depth target
                if (depth)
                    gpu.destroy(depth);
                auto made_depth =
                    gpu.create(image_desc{status.width, status.height, format::d32_sfloat, image_usage::depth_target});
                if (!made_depth) {
                    std::println("depth target: {}", made_depth.error().where);
                    return 1;
                }
                depth = *made_depth;
                depth_w = status.width;
                depth_h = status.height;
            }
            const float t = float(ns(begin - start)) / 1e9f;
            const auto transform = multiply(perspective(1.f, float(status.width) / float(status.height), .1f, 100.f),
                                            rotation(t * .9f, t * .6f, 5.f));
            auto slice = commands->upload(std::as_bytes(std::span{vertices}));
            if (!slice || !commands->begin_rendering(*image, {0.02f, 0.02f, 0.03f, 1}, depth, 1.f) ||
                !commands->bind(*pipeline)) {
                std::println("recording failed");
                return 1;
            }
            commands->set_depth(true, true, compare::less_or_equal);
            commands->push(constants{transform, slice->address, texture_index, sampler_index});
            commands->draw(36);
            commands->end_rendering();
        }
        recording.record(ns(hoshino::clock::qpc() - begin));
        const bool presenting = bool(*image);
        if (opt.exercise && frames == 450 && presenting) {
            ++frames; // dropped: the recorder's destructor submits and presents the frame
            return 0;
        }
        if (auto done = view.present(std::move(*commands)); !done) {
            std::println("present: {} (VkResult {})", done.error().where, done.error().native);
            return 1;
        }
        if (presenting) {
            const auto now = hoshino::clock::qpc();
            if (previous_present)
                interval.record(ns(now - previous_present));
            previous_present = now;
        } else {
            previous_present = 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(16)); // minimized: nothing to show
        }
        ++frames;
        return 0;
    };
    int failed = 0;
    auto running = [&] { return !state.quit && !failed && frames < opt.frames; };
    // Nested in pump: a frame from inside a modal loop. std::println may throw, so failures
    // terminate here rather than unwind through DispatchMessageW.
    auto modal_step = [&]() noexcept {
        if (running()) {
            failed = frame();
            ++modal_frames;
        }
    };
    while (running()) {
        window.pump(modal_step);
        if (running())
            failed = frame();
    }
    (void)gpu.wait(gpu.submitted());
    keys.shutdown();
    if (failed)
        return failed;

    const auto status = view.status();
    std::println("{} frames, {} presents, {} swapchain builds ({} suboptimal, {} out of date), {} x {}, {} images, "
                 "mode {}",
                 frames, status.presents, status.rebuilds, status.suboptimal, status.out_of_date, status.width,
                 status.height, status.images, name(status.mode));
    if (modal_frames)
        std::println("{} frames ran inside a move, resize or system-menu loop", modal_frames);
    recording.print("CPU record");
    interval.print("present to present");
    // FIFO presents at most one image per refresh. Faster means the compositor never showed the
    // window (hidden behind others, or opened without focus), so pacing was not exercised.
    std::array<nangong::display, 8> displays{};
    if (auto n = nangong::displays(displays); n && *n && displays[0].hz) {
        const double period = 1000.0 / displays[0].hz;
        std::println("display refresh {} Hz ({:.2f} ms)", displays[0].hz, period);
        if (status.mode == present_mode::fifo && interval.count && interval.percentile(50) < period / 2)
            std::println("warning: FIFO presents ran faster than the display; was the window visible?");
    }
    const auto report = gpu.validation();
    std::println("validation: {} errors, {} warnings, {} loader notices{}{}", report.errors, report.warnings,
                 report.notices, report.errors || report.warnings ? "; first: " : "", report.first.data());
    return report.errors || report.warnings ? 2 : 0;
}
}

int main(int argc, char **argv) {
    demo::options opt;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--prefer" && i + 1 < argc)
            opt.prefer = argv[++i];
        else if (a == "--no-validation")
            opt.validation = false;
        else if (a == "--mailbox")
            opt.mailbox = true;
        else if (a == "--exercise") {
            opt.exercise = true;
            opt.frames = std::min<std::uint64_t>(opt.frames, 500);
        }
        else if (a == "--frames" && i + 1 < argc)
            opt.frames = std::strtoull(argv[++i], nullptr, 10);
        else {
            std::println("usage: aria_surface_demo [--prefer NAME] [--no-validation] [--mailbox] [--frames N] [--exercise]");
            return 1;
        }
    }
    return demo::run(opt);
}
