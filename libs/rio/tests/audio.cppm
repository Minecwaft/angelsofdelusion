export module rio.test;
import std;
import rio;
import rio.windows;
import madi;
import madi.bench;

namespace rio::win {
// In-memory endpoint exercises the same negotiation code, including reactivation.
struct model {
    unsigned scenario, activations{}, attempts{}, released{};
    void Release() { ++released; }
    long GetDevicePeriod(std::int64_t *normal, std::int64_t *minimum) {
        *normal = 100000;
        *minimum = 10000;
        return success;
    }
    long IsFormatSupported(auto, auto *, auto) {
        return scenario == 1 || scenario == 5 ? unsupported_format : success;
    }
    long QueryInterface(const auto &, void **p) {
        *p = this;
        return success;
    }
    long GetSharedModeEnginePeriod(auto *, unsigned *def, unsigned *base, unsigned *lo, unsigned *hi) {
        *def = 128;
        *base = 16;
        *lo = 64;
        *hi = 480;
        return success;
    }
    long InitializeSharedAudioStream(unsigned long, unsigned, auto *, void *) {
        ++attempts;
        return scenario == 6 ? device_invalidated : success;
    }
    long Initialize(auto mode, unsigned long flags, std::int64_t a, std::int64_t b, auto *,
                       void *) {
        ++attempts;
        if (mode == shared_mode)
            return flags & convert_pcm ? success : failure_code;
        if (a != b || !a)
            return failure_code;
        if (scenario == 2)
            return device_in_use;
        if (attempts == 1)
            return unaligned_buffer;
        return a == 40000 && activations == 2 && released == 1 ? success : failure_code;
    }
    long GetBufferSize(unsigned *n) {
        *n = 192;
        return success;
    }
    long GetStreamLatency(std::int64_t *n) {
        *n = 50000;
        return success;
    }
};
result<void> activate(model *endpoint, com<model> &client) {
    client.reset();
    ++endpoint->activations;
    client = com<model>(endpoint);
    return {};
}
}
namespace rio::wasapi {
bool simulate(unsigned scenario) {
    win::model endpoint{scenario};
    device_config cfg{scenario < 3 ? backend::wasapi_exclusive : backend::wasapi_shared,
                      {},
                      scenario == 4   ? 65u
                      : scenario == 5 ? 0u
                                      : 128u};
    device_info info;
    auto result = [&] {
        win::com<win::model> client;
        return win::prepare<win::model>(&endpoint, client, cfg, info);
    }();
    if (!endpoint.released)
        return false;
    if (scenario == 0)
        return result && info.period == 192 && endpoint.released == 2 && endpoint.attempts == 2;
    if (scenario == 3)
        return result && info.period == 128 && info.latency_frames == 240 && endpoint.released == 2;
    if (scenario == 5)
        return result && info.conversion && info.period == 480;
    return !result && result.error().code == (scenario == 1   ? error::format
                                              : scenario == 2 ? error::busy
                                              : scenario == 4 ? error::period
                                                              : error::reset);
}
}

export namespace rio_tests {
using namespace rio;
[[=madi::Suite{"device", "WASAPI negotiation alignment failure and cleanup"}]] void negotiation() {
    for (unsigned i = 0; i <= 6; ++i)
        madi::EXPECT!(wasapi::simulate(i));
}
struct fixture {
    controller control;
    mixer mix{control};
    planar output;
    std::array<float, 4> pcm{.25f, .5f, -.5f, 1};
    bank_handle bank = *control.begin_bank();
    clip_handle source = *control.attach(bank, {{}, pcm, nullptr, 1, 0, 4});
    bool step(unsigned n) { return mix.render(output, n).has_value(); }
};
[[=madi::Suite{"device","Preferred endpoint recovery preserves timeline and latest intent"}]]
void reconnect() {
    wasapi::endpoints list{};
    auto a=wasapi::identify_endpoint(L"A"),b=wasapi::identify_endpoint(L"B");
    list.preferred=b;list.list.push_back({b});
    madi::EXPECT!(list.route(a)==b);
    list.list.clear();
    madi::EXPECT!(list.route(a)==a && list.route({})==wasapi::endpoint_key{});
    list.list.push_back({a});list.list.push_back({b});
    madi::EXPECT!(list.route(a)==b && list.find(b)==1);
    wasapi::routing routes;
    routes.select(b);routes.select(a);
    wasapi::endpoint_key latest{};
    while(routes.requests.pop(latest)) {}
    madi::EXPECT!(latest==a);
    fixture f;
    f.pcm.fill(.5f);
    madi::REQUIRE!(f.control.play({f.source},0));
    madi::REQUIRE!(f.control.volume(0,0,0,4));
    madi::REQUIRE!(f.step(4));
    madi::EXPECT!(f.output.left[0]>f.output.left[1] && f.output.left[3]==0);
    output_device device{f.mix};
    madi::REQUIRE!(device.discard(quantum+8));
    madi::EXPECT!(f.control.now()==quantum+12);
}
[[=madi::Suite{"mixer","bus and master fades ramp every sample within a block"}]]
void bus_fade() {
    fixture f;
    f.pcm.fill(.5f);
    auto loop=*f.control.attach(f.bank,{{},f.pcm,nullptr,1,0,4});
    madi::REQUIRE!(f.control.play({.source=loop},0));
    madi::REQUIRE!(f.control.volume(0,0,0,8) && f.control.volume(2,.5f,0,4));
    madi::REQUIRE!(f.step(16));
    bool exact=true;
    for(unsigned j=0;j<16;++j) {
        const float bus=j<8 ? 1-float(j+1)/8 : 0, master=j<4 ? 1-.5f*float(j+1)/4 : .5f;
        exact &= std::abs(f.output.left[j]-.5f*bus*master)<1e-6f;
    }
    madi::EXPECT!(exact);
}
[[=madi::Suite{"device","AVX-512 convert matches store for every format"}]]
void convert_formats() {
    planar p{};
    std::minstd_rand rng(7);
    const float edges[]{0.f, -0.f, 1.f, -1.f, 2.f, -2.f, .99999f, -.99999f, 1.f-1.f/65536, .5f/32768, 1.5f/32768,
                        2.5f/32768, -2.5f/32768, std::numeric_limits<float>::infinity(),
                        -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN(),
                        std::numeric_limits<float>::denorm_min(), .5f/8388608, 1.f-1.f/(1<<24)};
    for (unsigned i = 0; i < quantum; ++i) {
        p.left[i] = i < std::size(edges) ? edges[i] : float(int(rng() % 4001) - 2000) / 1000;
        p.right[i] = i < std::size(edges) ? -edges[std::size(edges) - 1 - i] : float(rng()) / float(rng.max()) * 2 - 1;
    }
    bool same = true;
    for (auto f : {format::f32, format::s16, format::s24, format::s24_in_32, format::s32})
        for (unsigned count : {0u, 7u, 16u, 37u, quantum}) {
            std::vector<std::byte> fast(quantum * 8 + 8, std::byte{0x5A}), slow(fast);
            convert(p, count, f, fast.data());
            for (unsigned i = 0; i < count; ++i) {
                store(slow.data() + i * 2 * width(f), f, p.left[i]);
                store(slow.data() + (i * 2 + 1) * width(f), f, p.right[i]);
            }
            same &= fast == slow;
        }
    madi::EXPECT!(same);
}
[[=madi::Suite{"mixer","spatial impulse directions, tails and live mode changes"}]]
void spatial_impulse() {
    auto impulse=[](float az,float el) {
        fixture f;
        f.pcm={.25f,0,0,0};
        auto one=*f.control.attach(f.bank,{{},f.pcm,nullptr,1});
        (void)f.control.play({.source=one,.spatial={az,el,1,1}},0);
        (void)f.step(128);
        std::array<float,256> result{};
        for(unsigned i=0;i<128;++i) {
            result[i]=f.output.left[i];
            result[i+128]=f.output.right[i];
        }
        return result;
    };
    auto l=impulse(-90,0),r=impulse(90,0);
    float near=0,far=0;
    for(unsigned i=0;i<128;++i) {
        madi::EXPECT!(l[i]==r[i+128] && r[i]==l[i+128]);
        near+=l[i]*l[i];far+=r[i]*r[i];
    }
    madi::EXPECT!(near>far && far>0);
    madi::EXPECT!(impulse(0,90)!=impulse(0,-90));
    madi::EXPECT!(impulse(0,0)!=impulse(180,0));
    fixture f;
    madi::EXPECT!(!f.control.play({.source=f.source,.spatial={0,91,1,1}},0));
    auto one=*f.control.attach(f.bank,{{},f.pcm,nullptr,1});
    madi::REQUIRE!(f.control.play({.source=one,.spatial={0,0,1,1}},0) && f.step(128));
    reply a{};
    madi::REQUIRE!(f.control.poll(a));
    madi::REQUIRE!(f.control.play({.source=f.source,.spatial={0,0,1,1}},128) && f.step(1));
    reply b{};
    madi::REQUIRE!(f.control.poll(b));
    madi::EXPECT!(f.control.spatialize(a.voice,{0,0,1,0},129) && f.step(1));
    madi::EXPECT!(f.mix.counters().stale==1);
    madi::EXPECT!(f.control.spatialize(b.voice,{30,0,1,0},130) && f.step(128));
}
[[=madi::Suite{"mixer", "silence interpolation and single sample loops"}]] void interpolation() {
    fixture f;
    madi::REQUIRE!(f.step(512));
    madi::EXPECT!(std::ranges::all_of(f.output.left,[](float x){return x==0;}));
    madi::EXPECT!(!f.step(513));
    auto h = f.control.attach(f.bank, {{}, f.pcm, nullptr, 1, 1, 2});
    madi::REQUIRE!(h);
    madi::REQUIRE!(f.control.play({*h,{1,.5f},unity/2},512)&&f.step(5));
    madi::EXPECT!(f.output.left[0]==.25f&&f.output.left[1]==.375f&&f.output.left[3]==.5f&&f.output.right[4]==.25f);
    reply ack{};
    madi::REQUIRE!(f.control.poll(ack)&&ack.accepted);
    madi::REQUIRE!(f.control.change(ack.voice,action::pitch,517,16*unity)&&f.step(5));
    madi::EXPECT!(f.output.left[4]==.5f);
}
[[=madi::Suite{"mixer", "fades pause stop and stale handles"}]] void fades() {
    fixture f;
    f.pcm.fill(1);
    madi::REQUIRE!(f.control.play({f.source},2)&&f.step(3));
    reply r{};
    madi::REQUIRE!(f.control.poll(r));
    madi::EXPECT!(f.output.left[1]==0&&f.output.left[2]==1);
    madi::
        REQUIRE!(f.control.change(r.voice,action::gain,3,4,{0,0})&&f.control.change(r.voice,action::gain,5,2,{1,1})&&f.step(5));
    madi::EXPECT!(f.output.left[1]==.75f&&f.output.left[2]==.5f&&f.output.left[3]==.75f&&f.output.left[4]==1);
    madi::
        REQUIRE!(f.control.change(r.voice,action::pause,8,1)&&f.control.change(r.voice,action::pause,9,0)&&f.control.change(r.voice,action::stop,9,2)&&f.step(4));
    madi::EXPECT!(f.output.left[0]==0&&f.output.left[1]==1&&f.output.left[2]==.5f&&f.output.left[3]==0);
    madi::REQUIRE!(f.control.change(r.voice,action::stop,12)&&f.step(1));
    madi::EXPECT!(f.mix.counters().stale==1);
}
[[=madi::Suite{"mixer", "gain ramps span blocks and resampled runs and seed steal tails"}]] void ramps() {
    auto near = [](float a, float b) { return std::abs(a - b) <= 1e-6f; };
    {
        fixture f;
        f.pcm.fill(1);
        madi::REQUIRE!(f.control.play({f.source,{1,.5f},0,128,bus::effects,200},0)&&f.step(100));
        bool ok = true;
        for (unsigned k = 0; k < 100; ++k)
            ok &= near(f.output.left[k],k/200.f)&&near(f.output.right[k],k/400.f);
        madi::REQUIRE!(f.step(150));
        for (unsigned k = 100; k < 250; ++k)
            ok &= near(f.output.left[k-100],k<200?k/200.f:1.f)&&near(f.output.right[k-100],k<200?k/400.f:.5f);
        madi::EXPECT!(ok);
    }
    {
        fixture f;
        f.pcm.fill(1);
        auto clip = f.control.attach(f.bank, {{}, f.pcm, nullptr, 1, 1, 3, 30032});
        madi::REQUIRE!(clip&&f.control.play({*clip,{1,1},0,128,bus::effects,200},0)&&f.step(256));
        bool ok = true;
        for (unsigned k = 0; k < 256; ++k)
            ok &= near(f.output.left[k],k<200?k/200.f:1.f);
        madi::EXPECT!(ok);
    }
    {
        fixture f;
        f.pcm.fill(1);
        for (unsigned i = 0; i < 63; ++i)
            madi::REQUIRE!(f.control.play({f.source,{0,0},0,200},0));
        madi::REQUIRE!(f.control.play({f.source,{1,1},0,1,bus::effects,200},0)&&f.step(100));
        madi::REQUIRE!(f.control.play({f.source,{0,0},0,1},100)&&f.step(2));
        madi::EXPECT!(f.mix.counters().steals==1&&near(f.output.left[0],99/200.f));
        madi::EXPECT!(near(f.output.left[1],63/64.f*99/200.f));
        madi::REQUIRE!(f.control.volume(0,0,f.control.now(),4) && f.step(4));
        madi::EXPECT!(f.output.left[3]==0 && f.output.right[3]==0);
    }
}
[[=madi::Suite{"mixer", "priority protection and deterministic stealing"}]] void steal() {
    fixture f;
    for (unsigned i = 0; i < 64; ++i) {
        auto result = f.control.play(
            {f.source, {.001f, .001f}, 0, (unsigned char)(i < 3 ? 4 : 6), i ? bus::effects : bus::music}, 0);
        madi::REQUIRE!(result);
    }
    madi::REQUIRE!(f.step(2));
    madi::REQUIRE!(f.control.play({f.source,{1,1},0,3},2)&&f.control.play({f.source,{1,1},0,4},2)&&f.step(65));
    reply r{};
    while (f.control.poll(r)) {
    }
    auto s = f.mix.counters();
    madi::EXPECT!(s.rejected==1&&s.steals==1&&s.peak==64&&r.voice.slot==1&&r.voice.generation==2);
}
[[=madi::Suite{"mixer", "block subdivision and allocation audit"}]] void subdivision() {
    fixture a, b;
    std::array<float, 2048> x{}, y{};
    for (auto *f : {&a, &b}) {
        madi::REQUIRE!(f->control.play({f->source,{.7f,.3f},30032,1,bus::effects,123},3));
        madi::REQUIRE!(f->control.play({f->source,{.5f,.7f},60211},400));
    }
    bool ok = true;
    auto counts = madi::bench::count([&] {
        ok = a.mix.render_block(x).has_value();
        for (unsigned i = 0; i < 2048; i += 34)
            ok &= b.mix.render_block(std::span(y).subspan(i, std::min(34u, 2048 - i))).has_value();
    });
    madi::REQUIRE!(counts&&counts->allocations_tracked);
    madi::EXPECT!(ok&&x==y&&counts->allocations==0);
}
[[=madi::Suite{"transport", "bounded handoff across owners"}]] void handoff() {
    spsc<unsigned, 32> q;
    std::jthread producer([&] {
        for (unsigned i = 0; i < 100000; ++i)
            while (!q.push_one(i))
                std::this_thread::yield();
    });
    bool ordered = true;
    for (unsigned i = 0; i < 100000; ++i) {
        unsigned n;
        while (!q.pop(n))
            std::this_thread::yield();
        ordered &= n == i;
    }
    producer.join();
    madi::EXPECT!(ordered&&!q.available());
}
[[=madi::Suite{"transport", "retirement reserve and quiescent completion"}]] void reserve() {
    fixture f;
    for (unsigned i = 0; i < 1016; ++i)
        madi::REQUIRE!(f.control.volume(0,1,10));
    madi::EXPECT!(!f.control.play({f.source},10)&&!f.control.volume(1,1,0));
    auto epoch = f.control.retire_generation(f.bank);
    madi::REQUIRE!(epoch);
    madi::EXPECT!(!f.control.completed_epoch()&&!f.control.play({f.source},10));
    f.mix.quiesce();
    madi::EXPECT!(f.control.completed_epoch()==*epoch);
}
[[=madi::Suite{"transport", "ten thousand generation swaps"}]] void swaps() {
    fixture f;
    for (unsigned i = 0; i < 10000; ++i) {
        auto bank = f.control.begin_bank();
        auto h = f.control.attach(*bank, {{}, f.pcm, nullptr, 1});
        madi::REQUIRE!(h&&f.control.play({*h},f.control.now())&&f.step(1));
        reply r{};
        madi::REQUIRE!(f.control.poll(r)&&r.accepted);
        auto epoch = f.control.retire_generation(*bank);
        madi::REQUIRE!(epoch&&*epoch>f.control.completed_epoch()&&!f.control.play({*h},f.control.now()));
        madi::REQUIRE!(f.step(1)&&f.control.completed_epoch()==*epoch&&f.output.left[0]==0);
    }
}
[[=madi::Suite{"transport", "starvation resumes without advancing source"}]] void starvation() {
    fixture f;
    stream_buffer stream;
    auto h = f.control.attach(f.bank, {{}, {}, &stream});
    madi::REQUIRE!(h&&f.control.play({*h},0)&&f.step(2));
    pcm16 frames[]{{16384, -16384}, {8192, -8192}};
    madi::REQUIRE!(stream.push(frames)&&f.step(2));
    madi::EXPECT!(f.output.left[0]==.5f&&f.output.right[0]==-.5f&&f.mix.counters().starved==3);
    stream.finish();
    madi::REQUIRE!(f.step(3));
    madi::EXPECT!(f.output.left[0]==.25f&&f.output.left[1]==0&&!stream.push(frames));
}
[[=madi::Suite{"device", "bounded conversion and period selection"}]] void conversion() {
    std::array<std::byte, 8> b{};
    store(b.data(), format::s32, 1);
    store(b.data() + 4, format::s32, -1);
    auto values = std::bit_cast<std::array<int, 2>>(b);
    madi::EXPECT!(values[0]==2147483647&&values[1]==std::numeric_limits<int>::min());
    store(b.data(), format::s24_in_32, .1234f);
    madi::EXPECT!(b[0]==std::byte{});
    store(b.data(), format::s24, 1);
    madi::EXPECT!(b[0]==std::byte{255}&&b[2]==std::byte{127});
    store(b.data(), format::s16, std::numeric_limits<float>::quiet_NaN());
    madi::EXPECT!(b[0]==std::byte{}&&b[1]==std::byte{}&&saturate(-2)==-1);
    constexpr float inf = std::numeric_limits<float>::infinity();
    madi::EXPECT!(limit(inf,1)==0&&limit(-inf,1)==0&&limit(std::numeric_limits<float>::quiet_NaN(),1)==0);
    madi::EXPECT!(limit(2,.5f)==.5f&&limit(-2,.5f)==-.5f&&limit(.25f,.5f)==.25f);
    madi::EXPECT!(writable(256,64,false)==192&&writable(256,64,true)==256&&!writable(16,17,false));
}
[[=madi::Suite{"device", "fake output service failure and restart"}]] void device() {
    fixture f;
    output_device d(f.mix);
    device_info list[]{{L"a", L"USB audio"}, {L"b", L"USB audio 2"}};
    madi::EXPECT!(!select_device(list,L"USB")&&select_device(list,L"b")==1);
    auto fake = [](output_device &out, const device_config &cfg) -> result<void> {
        if (!cfg.buffer_frames)
            return fail(error::busy);
        out.info.period = cfg.buffer_frames;
        std::array<float, 2048> mem{};
        auto p = reinterpret_cast<std::byte *>(mem.data());
        for (unsigned n : {1, 17, 513, 1024})
            out.fill(n, p)??;
        if (cfg.selected == backend::wasapi_exclusive)
            return fail(error::reset);
        return {};
    };
    d.run(*+fake, {});
    madi::EXPECT!(!d.status&&d.state==device_state::faulted);
    d.run(*+fake, {backend::wasapi_exclusive, {}, 128});
    madi::EXPECT!(!d.status&&d.stats.callbacks==4);
    d.run(*+fake, {backend::wasapi_shared, {}, 128});
    madi::EXPECT!(d.status&&d.state==device_state::closed);
}
[[=madi::Suite{"transport", "backpressure preserves every play acknowledgement"}]] void backlog() {
    fixture f;
    for (unsigned i = 0; i < 1024; ++i) {
        madi::REQUIRE!(f.control.play({f.source}, i));
        if (i < 1023)
            madi::REQUIRE!(f.step(1));
    }
    madi::EXPECT!(!f.control.play({f.source},1024));
    f.mix.quiesce();
    reply r{};
    for (unsigned i = 1; i <= 1024; ++i)
        madi::REQUIRE!(f.control.poll(r)&&r.sequence==i&&r.accepted==(i!=1024));
    madi::EXPECT!(!f.control.poll(r)&&!f.mix.counters().lost_replies&&f.control.can_play());
}
[[=madi::Suite{"device", "callback conversion limits and allocations"}]] void output_audit() {
    fixture f;
    mixer limited(f.control, {1, .125f});
    output_device d(limited);
    d.info.period = 128;
    std::array<std::byte, 8192> buffer{};
    madi::REQUIRE!(f.control.play({f.source},0));
    bool ok = true;
    auto counts = madi::bench::count([&] {
        for (auto encoding : {format::s16, format::s24, format::s24_in_32, format::s32, format::f32}) {
            d.info.encoding = encoding;
            ok &= d.fill(1024, buffer.data()).has_value();
        }
    });
    float x{};
    std::memcpy(&x, buffer.data(), 4);
    madi::REQUIRE!(counts&&counts->allocations_tracked);
    madi::EXPECT!(ok&&!counts->allocations&&x==.125f&&d.stats.callbacks==5);
    fp_scope fp;
    for (int i = -4; i <= 4; ++i) {
        store(buffer.data(), format::s16, float(i) / 65536);
        std::int16_t y{};
        std::memcpy(&y, buffer.data(), 2);
        madi::EXPECT!(y==std::nearbyint(i*.5));
    }
}
[[=madi::Suite{"mixer", "phase stays fractional after pitch changes"}]] void reference() {
    fixture f;
    auto clip = f.control.attach(f.bank, {{}, f.pcm, nullptr, 1, 1, 3, 30032});
    madi::REQUIRE!(clip&&f.control.play({*clip},0)&&f.step(1));
    reply r{};
    madi::REQUIRE!(f.control.poll(r)&&r.accepted);
    double phase = 30032. / 65536;
    for (unsigned step : {unity, 16 * unity, 30032u, unity / 4, unity}) {
        madi::REQUIRE!(f.control.change(r.voice,action::pitch,f.control.now(),step)&&f.step(512));
        for (unsigned j = 0; j < 512; ++j) {
            auto k = unsigned(phase);
            auto next = k == 2 ? 1 : k + 1;
            auto expected = f.pcm[k] + (f.pcm[next] - f.pcm[k]) * (phase - k);
            madi::REQUIRE!(f.output.left[j]==expected&&f.output.right[j]==expected);
            phase += step / 65536.;
            while (phase >= 3)
                phase -= 2;
        }
    }
}
struct constant_job {
    unsigned frames{};
    std::int16_t value{};
    bool valid() const noexcept { return frames != 0; }
    struct decoder {
        unsigned left, total;
        std::int16_t value;
        std::optional<unsigned> pull(std::span<std::int16_t> pcm) {
            const unsigned n = std::min<unsigned>(left, unsigned(pcm.size() / 2));
            std::fill_n(pcm.begin(), n * 2, value);
            left -= n;
            return n;
        }
        void rewind() { left = total; }
        unsigned pitch_step() const noexcept { return unity; }
    };
    std::optional<decoder> open() const { return decoder{frames, frames, value}; }
};
static_assert(stream_job<constant_job>);
[[=madi::Suite{"playback","music slots stream, switch and retire through the mixer"}]]
void music_slots() {
    controller ctl;
    mixer mix(ctl);
    tracks<constant_job> music;
    madi::EXPECT!(!music.prepare(ctl, {0, 1}, false));
    madi::REQUIRE!(music.play(ctl, {8192, 8192}, true));
    planar out{};
    madi::REQUIRE!(mix.render(out, 256)); // past the 128-frame fade-in
    madi::EXPECT!(out.left[255] == .125f && out.right[255] == .125f); // 0.25 at gain 0.5
    madi::REQUIRE!(music.prepare(ctl, {8192, -8192}, false));
    music.wait_ready();
    madi::REQUIRE!(music.commit(ctl));
    madi::REQUIRE!(mix.render(out, 256));
    madi::EXPECT!(out.left[255] == -.125f && out.right[255] == -.125f);
    madi::REQUIRE!(music.stop(ctl));
    mix.quiesce();
    music.collect(ctl);
    madi::EXPECT!(ctl.free_slots() == 256);
}
[[=madi::Suite{"playback","the timeline schedules confirmed ticks at the title tick length"}]]
void tick_length() {
    controller ctl;
    mixer mix(ctl);
    auto bank = *ctl.begin_bank();
    std::array<std::int16_t, 1> data{16384};
    auto clip = *ctl.attach(bank, {data, {}, nullptr, 1});
    timeline t;
    t.reset(bank.generation, 3, 400); // 120 Hz
    madi::REQUIRE!(t.confirm(ctl, {2, 0, 0, bank.generation}, clip, 2));
    std::array<float, 2 * 806> out{};
    madi::REQUIRE!(mix.render_block(out));
    madi::EXPECT!(out[2 * 802] == 0 && out[2 * 803] == .5f && out[2 * 804] == 0);
}
struct point3 {
    float x{}, y{}, z{};
    point3 operator-(point3 o) const { return {x - o.x, y - o.y, z - o.z}; }
};
[[=madi::Suite{"playback","tracked sources follow live owners and keep the focused player's cues"}]]
void tracked_sources() {
    controller ctl;
    mixer mix(ctl);
    auto bank = *ctl.begin_bank();
    std::array<float, 4096> data{};
    data.fill(.1f);
    auto clip = *ctl.attach(bank, {{}, data, nullptr, 1});
    source_tracker<point3, 3> sources;
    auto &field = sources.field;
    field.focus = 1;
    field.visible = 1u << 0; // the focused player is never in the visible set
    field.positions = {point3{100, 0, 0}, point3{0, 100, 0}, point3{0, 0, 100}};
    unsigned slots[3]{};
    for (unsigned owner = 0; owner < 3; ++owner) {
        const emitter<point3, 3> src{owner, {}, true, true};
        auto target = field.locate(src);
        auto sent = ctl.play({.source = clip, .spatial = target}, 0);
        sources.track(sent, src, target, 1u << 20);
    }
    planar out{};
    madi::REQUIRE!(mix.render(out, 16));
    reply r{};
    unsigned bound = 0;
    while (ctl.poll(r)) {
        sources.on_reply(r);
        if (r.accepted) slots[bound++] = r.voice.slot;
    }
    madi::REQUIRE!(bound == 3);
    sources.update(ctl);
    madi::EXPECT!(sources.voices[slots[0]].sequence && sources.voices[slots[1]].sequence &&
                  !sources.voices[slots[2]].sequence);
    ++sources.life[1];
    sources.refresh = 0;
    sources.update(ctl);
    madi::EXPECT!(sources.voices[slots[0]].sequence && !sources.voices[slots[1]].sequence);
    sources.reset();
    sources.update(ctl);
    madi::EXPECT!(!sources.voices[slots[0]].sequence);
}
}
