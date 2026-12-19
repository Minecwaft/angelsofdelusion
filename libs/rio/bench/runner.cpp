import std;
import rio;
import madi.bench;

namespace bench {
using namespace rio;
template <unsigned Voices, unsigned Frames, unsigned Pitch = 30032, bool Fade = true, unsigned Channels = 2>
struct workload {
    fp_scope fp;
    controller control;
    mixer renderer{control};
    std::array<float, 8192> pcm{};
    std::array<float, 2 * Frames> dst{};
    workload() {
        for (unsigned i = 0; i < pcm.size(); ++i)
            pcm[i] = (int(i % 29) - 14) / 64.f;
        auto bank = control.begin_bank();
        auto clip = control.attach(*bank, {{}, pcm, nullptr, Channels, 0, unsigned(pcm.size() / Channels), Pitch});
        for (unsigned i = 0; i < Voices; ++i)
            (void)control.play({*clip, {.01f, .012f}}, 0);
        (void)renderer.render_block(dst);
        reply r{};
        while (control.poll(r))
            if constexpr (Fade)
                (void)control.change(r.voice, action::gain, control.now(), 1000000000, {.02f, .005f});
    }
    void run() {
        auto ok = renderer.render_block(dst);
        madi::bench::do_not_optimize!(ok);
        madi::bench::do_not_optimize!(dst);
    }
};
template <class T>
[[=madi::bench::Benchmark{"rio", "render"},
  = madi::bench::types{^^workload<0, 256>, ^^workload<1, 256>, ^^workload<4, 256>, ^^workload<16, 256>,
                    ^^workload<32, 256>, ^^workload<64, 256>, ^^workload<1, 512>, ^^workload<16, 512>,
                    ^^workload<64, 512>, ^^workload<64, 32>, ^^workload<64, 64>, ^^workload<64, 128>,
                    ^^workload<64, 1024>, ^^workload<64, 256, 65536, false>, ^^workload<64, 256, 30106, false, 1>,
                    ^^workload<64, 256, 32768, false>, ^^workload<64, 256, 60211, false>}]] void render(T &f) {
    f.run();
}

struct recovery_fixture : workload<64,256> {
    output_device sink{renderer};
    bool mute{};
};
[[=madi::bench::Benchmark{"rio","discard-ramp"}]] void recovery(recovery_fixture &f) {
    f.mute=!f.mute;
    (void)f.control.volume(0,f.mute?0.f:1.f,f.control.now(),128);
    auto ok=f.sink.discard(256);
    madi::bench::do_not_optimize!(ok);
}
// 64 voices (8 positional) while the effects bus and the master fade for longer than the run.
struct bus_fade : workload<64, 256, 30032, false> {
    bus_fade() {
        (void)control.volume(0, 0.f, control.now(), 1000000000);
        (void)control.volume(2, .5f, control.now(), 1000000000);
    }
};
[[=madi::bench::Benchmark{"rio", "bus-fade"}]] void fading(bus_fade &f) { f.run(); }
template<unsigned Count> struct positional {
    fp_scope fp;
    controller control;
    mixer mix{control};
    planar out{};
    std::array<float,512> pcm{};
    std::array<voice_handle,Count> handles{};
    unsigned cycle{};
    positional() {
        for(unsigned i=0;i<pcm.size();++i) pcm[i]=(int(i%23)-11)*.001f;
        auto bank=control.begin_bank();
        auto clip=control.attach(*bank,{{},pcm,nullptr,2,0,256,30032});
        for(unsigned i=0;i<64;++i)
            (void)control.play({.source=*clip,.spatial=i<Count?spatial_target{45,30,1,1}:spatial_target{}},0);
        (void)mix.render(out,256);
        reply ack{};
        while(control.poll(ack)) if(ack.voice.slot<Count) handles[ack.voice.slot]=ack.voice;
    }
};
template<class T>
[[=madi::bench::Benchmark{"rio","spatial"},=madi::bench::types{^^positional<8>,^^positional<64>}]]
void spatial(T &f) {
    if(f.cycle%3==0) for(auto h:f.handles)
        (void)f.control.spatialize(h,{float(f.cycle%180),-25,.5f,1},f.control.now());
    ++f.cycle;
    (void)f.mix.render(f.out,256);
    madi::bench::do_not_optimize!(f.out);
}

struct converters {
    planar p{};
    std::array<std::byte, 4096> output{};
    converters() {
        for (unsigned i = 0; i < 512; ++i) {
            p.left[i] = i / 512.f;
            p.right[i] = -p.left[i];
        }
    }
};
[[=madi::bench::Benchmark{"rio", "convert-all"}]] void conversion(converters &f) {
    for (auto type : {format::f32, format::s16, format::s24, format::s24_in_32, format::s32}) {
        convert(f.p, 256, type, f.output.data());
        madi::bench::do_not_optimize!(f.output);
    }
}
[[=madi::bench::Benchmark{"sink", "interleave"}]] void interleave(converters &f) {
    convert(f.p, 256, format::s32, f.output.data());
    madi::bench::do_not_optimize!(f.output);
}
struct transport {
    spsc<command, 1024> queue;
};
[[=madi::bench::Benchmark{"rio", "queue-burst"}]] void burst(transport &t) {
    command cmd{};
    for (unsigned i = 0; i < 64; ++i) {
        cmd.slot = i;
        (void)t.queue.push_one(cmd);
    }
    while (t.queue.pop(cmd))
        madi::bench::do_not_optimize!(cmd);
}
struct stream_case {
    controller control;
    mixer mix{control};
    stream_buffer first, second;
    std::array<pcm16, 256> values{};
    planar target;
    stream_case() {
        auto b = control.begin_bank();
        for (auto *stream : {&first, &second}) {
            (void)stream->push(values);
            auto c = control.attach(*b, {{}, {}, stream});
            (void)control.play({*c}, 0);
        }
    }
};
[[=madi::bench::Benchmark{"rio", "dual-stream"}]] void music(stream_case &f) {
    (void)f.first.push(f.values);
    (void)f.second.push(f.values);
    auto ok = f.mix.render(f.target, 256);
    madi::bench::do_not_optimize!(ok);
    madi::bench::do_not_optimize!(f.target);
}
struct single_stream {
    controller control;
    mixer mix{control};
    stream_buffer stream;
    std::array<pcm16, 256> values{};
    planar target;
    single_stream() {
        auto b = control.begin_bank();
        (void)stream.push(values);
        auto c = control.attach(*b, {{}, {}, &stream});
        (void)control.play({*c}, 0);
    }
};
[[=madi::bench::Benchmark{"rio", "single-stream"}]] void single(single_stream &f) {
    (void)f.stream.push(f.values);
    auto ok = f.mix.render(f.target, 256);
    madi::bench::do_not_optimize!(ok);
    madi::bench::do_not_optimize!(f.target);
}
struct uncached {
    command items[1024]{};
    alignas(64) std::atomic<u64> head{};
    alignas(64) std::atomic<u64> tail{};
};
[[=madi::bench::Benchmark{"queue", "uncached"}]] void baseline(uncached &f) {
    command c{};
    for (unsigned i = 0; i < 64; ++i) {
        auto h = f.head.load(std::memory_order_relaxed);
        if (h - f.tail.load(std::memory_order_acquire) >= 1024)
            break;
        c.slot = i;
        f.items[h % 1024] = c;
        f.head.store(h + 1, std::memory_order_release);
    }
    for (;;) {
        auto t = f.tail.load(std::memory_order_relaxed);
        if (t == f.head.load(std::memory_order_acquire))
            break;
        c = f.items[t % 1024];
        f.tail.store(t + 1, std::memory_order_release);
        madi::bench::do_not_optimize!(c);
    }
}
[[=madi::bench::Benchmark{"queue", "typical"}]] void typical(transport &f) {
    command cmd{};
    (void)f.queue.push_one(cmd);
    (void)f.queue.pop(cmd);
    madi::bench::do_not_optimize!(cmd);
}
[[=madi::bench::Benchmark{"sink", "float-auto"}]] void float_auto(converters &f) {
    float dst[512];
    for (unsigned i = 0; i < 256; ++i) {
        dst[i * 2] = saturate(f.p.left[i]);
        dst[i * 2 + 1] = saturate(f.p.right[i]);
    }
    madi::bench::do_not_optimize!(dst);
}
[[=madi::bench::Benchmark{"sink", "float-reference"}]] void float_reference(converters &f) {
    convert(f.p, 256, format::f32, f.output.data());
    madi::bench::do_not_optimize!(f.output);
}
struct masks {
    u64 mask = 0x1000800100000001ull;
    unsigned positions[64]{};
};
[[=madi::bench::Benchmark{"iteration", "mask"}]] void mask(masks &f) {
    for (u64 m = f.mask; m; m &= m - 1)
        ++f.positions[std::countr_zero(m)];
    madi::bench::do_not_optimize!(f.positions);
}
[[=madi::bench::Benchmark{"iteration", "scan"}]] void scan(masks &f) {
    for (unsigned i = 0; i < 64; ++i)
        if ((f.mask >> i) & 1)
            ++f.positions[i];
    madi::bench::do_not_optimize!(f.positions);
}
struct changing {
    controller control;
    mixer mix{control};
    std::array<std::int16_t, 1024> pcm{};
    std::array<voice_handle, 64> voices{};
    planar out;
    unsigned parity{};
    changing() {
        auto b = *control.begin_bank();
        auto mono = *control.attach(b, {pcm, {}, nullptr, 1, 0, 1024});
        auto stereo_clip = *control.attach(b, {pcm, {}, nullptr, 2, 0, 512});
        for (unsigned i = 0; i < 64; ++i)
            (void)control.play({i % 2 ? mono : stereo_clip}, 0);
        (void)mix.render(out, 1);
        reply ack{};
        while (control.poll(ack))
            voices[ack.voice.slot] = ack.voice;
    }
};
[[=madi::bench::Benchmark{"rio", "mixed-pitch"}]] void mixed(changing &f) {
    f.parity ^= 1;
    for (auto h : f.voices)
        (void)f.control.change(h, action::pitch, f.control.now(), f.parity ? 30032 : 65536);
    auto ok = f.mix.render(f.out, 256);
    madi::bench::do_not_optimize!(ok);
    madi::bench::do_not_optimize!(f.out);
}
struct pressure : workload<64, 256> {
    clip_handle clip{};
    pressure() {
        auto bank = control.begin_bank();
        clip = *control.attach(*bank, {{}, pcm, nullptr, 1, 0, 8192});
    }
};
[[=madi::bench::Benchmark{"lifecycle", "64-steals"}]] void steal(pressure &f) {
    for (unsigned i = 0; i < 64; ++i)
        (void)f.control.play({f.clip, {.01f, .01f}}, f.control.now());
    f.run();
    reply r{};
    while (f.control.poll(r))
        madi::bench::do_not_optimize!(r);
}
[[=madi::bench::Benchmark{"lifecycle", "bank"}]] void swap_bank(workload<0, 32> &f) {
    auto b = *f.control.begin_bank();
    auto c = *f.control.attach(b, {{}, f.pcm});
    (void)f.control.play({c}, f.control.now());
    (void)f.control.retire_generation(b);
    f.run();
    reply r{};
    (void)f.control.poll(r);
    madi::bench::do_not_optimize!(r);
}
struct kernels {
    struct voice {
        float gain, slope;
        u64 phase;
        unsigned source, step;
    };
    alignas(64) voice aos[64]{};
    alignas(64) float gain[64]{}, slope[64]{};
    alignas(64) float src[257]{}, left[256]{}, right[256]{}, both[512]{};
    kernels() {
        for (unsigned i = 0; i < 64; ++i) {
            gain[i] = aos[i].gain = i / 64.f;
            slope[i] = aos[i].slope = .00001f;
        }
        for (unsigned i = 0; i < 256; ++i)
            src[i] = (int(i % 31) - 15) / 8.f;
        src[256] = src[0];
    }
};
[[=madi::bench::Benchmark{"layout", "aos"}]] void aos(kernels &f) {
    for (auto &v : f.aos)
        v.gain += v.slope;
    madi::bench::do_not_optimize!(f.aos);
}
[[=madi::bench::Benchmark{"layout", "soa"}]] void soa(kernels &f) {
    for (unsigned i = 0; i < 64; ++i)
        f.gain[i] += f.slope[i];
    madi::bench::do_not_optimize!(f.gain);
}
template <unsigned Mode> struct kernel : kernels {
    static constexpr unsigned id = Mode;
};
template <class T>
[[=madi::bench::Benchmark{"candidate", "kernel"},
  = madi::bench::types{^^kernel<0>, ^^kernel<1>, ^^kernel<2>, ^^kernel<3>, ^^kernel<4>, ^^kernel<5>, ^^kernel<6>,
                    ^^kernel<7>, ^^kernel<8>, ^^kernel<9>, ^^kernel<10>, ^^kernel<11>}]] void candidate(T &f) {
    constexpr unsigned mode = T::id;
    if constexpr (mode < 4) {
        // Start near the end of a 256-frame loop. Exactly one wrap in this block.
        constexpr unsigned start = 200 * unity, step = 30032, end = 256 * unity;
        constexpr unsigned split = (end - start + step - 1) / step;
        auto run = [&](unsigned first, unsigned last, unsigned offset) {
            for (unsigned j = first; j < last; ++j) {
                unsigned p = start + j * step - offset;
                if constexpr (mode == 0)
                    if (p >= end)
                        p -= end;
                unsigned i = p >> 16;
                float frac = float(p & 65535) / unity;
                if constexpr (mode == 3) {
                    double at = double(start + j * step) / unity;
                    i = unsigned(at) % 256;
                    frac = float(at - unsigned(at));
                }
                auto next = mode == 2 ? i + 1 : (i + 1) % 256;
                f.left[j] = f.src[i] + (f.src[next] - f.src[i]) * frac;
            }
        };
        if constexpr (mode == 0 || mode == 3)
            run(0, 256, 0);
        else {
            run(0, split, 0);
            run(split, 256, end);
        }
    } else if constexpr (mode == 4 || mode == 5) {
        for (unsigned j = 0; j < 256; ++j) {
            if constexpr (mode == 4) {
                f.left[j] += f.src[j];
                f.right[j] += .5f * f.src[j];
            } else {
                f.both[j * 2] += f.src[j];
                f.both[j * 2 + 1] += .5f * f.src[j];
            }
        }
    } else if constexpr (mode == 6 || mode == 7) {
        float ramp = 0;
        for (unsigned j = 0; j < 256; ++j) {
            f.left[j] = f.src[j] * (mode == 6 ? ramp : j / 256.f);
            ramp += 1.f / 256;
        }
    } else if constexpr (mode == 8 || mode == 9) {
        for (unsigned j = 0; j < 256; ++j) {
            auto x = f.src[j];
            f.left[j] = mode == 8 ? saturate(x) : x / (1 + std::abs(x));
        }
    } else {
        auto run = [&] {
            for (unsigned j = 0; j < 256; ++j)
                f.left[j] = f.src[j] * std::numeric_limits<float>::min() * .125f;
        };
        if constexpr (mode == 10)
            run();
        else {
            fp_scope scope;
            run();
        }
    }
    madi::bench::do_not_optimize!(f.left);
    madi::bench::do_not_optimize!(f.right);
    madi::bench::do_not_optimize!(f.both);
}
template <unsigned N> struct capacity {
    spsc<pcm16, N> ring;
    pcm16 frames[256]{};
};
template <class T>
[[=madi::bench::Benchmark{"stream", "capacity"},
  = madi::bench::types{^^capacity<1024>, ^^capacity<2048>, ^^capacity<8192>}]] void capacities(T &f) {
    (void)f.ring.push(f.frames);
    for (auto &v : f.frames)
        (void)f.ring.pop(v);
    madi::bench::do_not_optimize!(f.frames);
}
[[=madi::bench::Benchmark{"queue", "empty"}]] void empty(transport &t) {
    command c{};
    auto ok = t.queue.pop(c);
    madi::bench::do_not_optimize!(ok);
}
[[=madi::bench::Benchmark{"queue", "saturated"}]] void full(transport &t) {
    command c{};
    for (unsigned i = 0; i < 1025; ++i) {
        auto ok = t.queue.push_one(c);
        madi::bench::do_not_optimize!(ok);
    }
    while (t.queue.pop(c))
        madi::bench::do_not_optimize!(c);
}
}
consteval {
    madi::bench::build_runner();
}
