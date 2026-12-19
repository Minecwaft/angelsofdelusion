export module mojo.demo;
import std;
import norma;
import hoshino;
import rio;
import rio.windows;
import mojo.assets;
import mojo.audio_assets;
import mojo.audio;

namespace mojo::demo {
using namespace rio;
struct options {
    device_config cfg;
    norma::path image, offline;
    unsigned track = 3570, seconds = 30;
    bool stages{}, list{}, tracks{}, scenario{}, stats{}, loop{}, live{};
};
std::string utf(const std::wstring &s) {
    auto text = norma::path(s).u8string();
    return {reinterpret_cast<const char *>(text.data()), text.size()};
}
template <class T> bool number(std::string_view s, T &x) {
    auto last = s.data() + s.size();
    auto parsed = std::from_chars(s.data(), last, x);
    return parsed.ec == std::errc{} && parsed.ptr == last;
}
result<options> parse(int argc, wchar_t **argv) {
    options o{};
    for (int i = 1; i < argc; ++i) {
        std::wstring_view arg(argv[i]);
        if (arg == L"--check-stages")
            o.stages = true;
        else if (arg == L"--stats")
            o.stats = true;
        else if (arg == L"--loop")
            o.loop = true;
        else if (arg == L"--list-devices")
            o.list = true;
        else if (arg == L"--list-tracks")
            o.tracks = true;
        else if (!arg.starts_with(L"--") && o.image.empty())
            o.image = argv[i];
        else if (++i >= argc)
            return fail(error::argument);
        else if (arg == L"--backend") {
            std::wstring_view b(argv[i]);
            o.live = true;
            if (b == L"exclusive")
                o.cfg.selected = backend::wasapi_exclusive;
            else if (b != L"shared")
                return fail(error::argument);
        } else if (arg == L"--device")
            o.cfg.device = argv[i];
        else if (arg == L"--offline")
            o.offline = argv[i];
        else if (arg == L"--scenario" && std::wstring_view(argv[i]) == L"comparison")
            o.scenario = true;
        else if (arg == L"--duration" && number(utf(argv[i]), o.seconds) && o.seconds && o.seconds <= 3600) {
        } else if (arg == L"--track" && number(utf(argv[i]), o.track)) {
        } else if (arg == L"--buffer-frames" && number(utf(argv[i]), o.cfg.buffer_frames)) {
        } else
            return fail(error::argument);
    }
    if (!o.list && o.image.empty())
        return fail(error::argument);
    if ((o.live && !o.offline.empty()) || (o.stages && o.offline.empty()))
        return fail(error::argument);
    return o;
}
template <class T> result<T> asset(norma::result<T> r) {
    if (!r)
        return fail(error::format, long(r.error().record), hoshino::reflection::enum_name(r.error().code));
    return std::move(*r);
}
struct player {
    controller ctl;
    mixer mix{ctl, {.2f}};
    audio::effects fx;
    audio::tracks bgm;
    std::optional<assets::StageAssets> stage;
    voice_handle song{};
    u64 song_request{};
    ~player() { mix.quiesce(); }
    result<void> music(const assets::DiscAssetSource &src, unsigned id, bool loop) {
        if (std::find(std::begin(sound::music), std::end(sound::music), id) == std::end(sound::music))
            return fail(error::missing);
        auto desc = asset(sound::open(src, id))??;
        song_request = bgm.play(ctl, desc, loop)??;
        song = {};
        return {};
    }
    result<void> swap_stage(assets::DiscAssetSource &src, unsigned world, bool offline = false) {
        auto next = asset(src.load_stage({world, 1}))??;
        auto epoch = ctl.retire_generation(fx.bank)??;
        if (offline)
            mix.quiesce();
        // Only the cold control thread waits for the audio boundary.
        for (unsigned i = 0; i < 2000 && ctl.completed_epoch() < epoch; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (ctl.completed_epoch() < epoch)
            return fail(error::timeout);
        fx.bank = {};
        fx.bind(ctl, ctl.earliest())??;
        stage.emplace(std::move(next));
        return {};
    }
    void replies() {
        reply r{};
        while (ctl.poll(r))
            if (r.sequence == song_request && r.accepted)
                song = r.voice;
        bgm.collect(ctl);
    }
    result<void> script() {
        // Use identical sample positions on all sinks.
        for (unsigned tick = 30; tick < 1800; tick += 60)
            for (unsigned i = 0; i < 4; ++i) {
                auto id = 3501 + (tick / 60 + i) % 68;
                auto step = fx.sounds[id - 3501].step;
                fx.confirm(ctl, {tick, i, id, fx.bank.generation, {.15f, .15f}, step + i * 512}, tick)??;
            }
        return {};
    }
};
void counters(statistics s) {
    std::println(
        "frames {} peak {} steals {} rejected {} late {} stale {} missing frames {} queue peak {} lost replies {} tail overflow {}",
        s.frames, s.peak, s.steals, s.rejected, s.late, s.stale, s.starved, s.queue_peak, s.lost_replies,
        s.tail_overflows);
}
void timings(std::string_view label, const histogram &h) {
    if (h.count)
        std::println("{} us min {:.3f} median {:.3f} p95 {:.3f} p99 {:.3f} max {:.3f} count {}", label,
                     h.minimum / 1000., h.percentile(50), h.percentile(95), h.percentile(99), h.maximum / 1000.,
                     h.count);
}
result<void> offline(player &p, const options &o) {
    fp_scope fp;
    auto render = [&](const norma::writer &write) -> norma::result<void> {
        unsigned frames = o.seconds * rate;
        std::array<unsigned, 11> head{0x46464952, frames * 4 + 36, 0x45564157, 0x20746d66, 16,        0x20001,
                                      rate,       rate * 4,        0x100004,   0x61746164, frames * 4};
        write(std::as_bytes(std::span(head)))??;
        planar block;
        std::array<std::byte, quantum * 4> pcm;
        while (frames) {
            while (!p.bgm.primed(quantum))
                std::this_thread::yield();
            auto n = std::min(quantum, frames);
            if (p.bgm.failed() || !p.mix.render(block, n))
                return norma::fail(norma::error_code::invalid_record, norma::operation::decode);
            convert(block, n, format::s16, pcm.data());
            write(norma::bytes(pcm).first(n * 4))??;
            frames -= n;
            p.replies();
        }
        return {};
    };
    asset(norma::publish_file(o.offline, false, render))??;
    return {};
}
result<void> interactive(player &p, assets::DiscAssetSource &src, output_device &out, bool loop) {
    std::println(
        "music ID | fx ID | pitch factor | gain value | fade value frames | pause | resume | stop | loop | stage world | stats | quit");
    char line[256];
    auto read_command = [&]() {
        unsigned pos = 0;
        for (;;) {
            int ch = std::getchar();
            if (ch < 0)
                return false;
            if (ch == '\n') {
                line[pos] = 0;
                return true;
            }
            if (pos + 1 < sizeof(line))
                line[pos++] = char(ch);
        }
    };
    while (out.state.load() == device_state::running && read_command()) {
        p.replies();
        std::string_view s(line);
        s = s.substr(0, s.find_first_of("\r\n"));
        auto token = [&]() {
            auto n = s.find(' ');
            auto part = s.substr(0, n);
            s = n == s.npos ? std::string_view{} : s.substr(n + 1);
            return part;
        };
        auto op = token();
        if (op == "quit")
            break;
        auto command = [&]() -> result<void> {
            unsigned id{}, duration{};
            float value{};
            auto now = p.ctl.earliest();
            if (op == "music" && number(s, id))
                return p.music(src, id, loop);
            if (op == "stage" && number(s, id))
                return p.swap_stage(src, id);
            if (op == "stats") {
                std::println("submitted frames {}", p.ctl.now());
                return {};
            }
            if (op == "loop") {
                loop = !loop;
                p.bgm.repeat(loop);
                return {};
            }
            if (op == "stop")
                return p.bgm.stop(p.ctl);
            if (op == "fx" && number(s, id) && id >= 3501 && id <= 3568)
                p.ctl.play({p.fx.sounds[id - 3501].clip}, now)??;
            else if (op == "pause" || op == "resume")
                p.ctl.change(p.song, action::pause, now, op == "pause")??;
            else if (op == "pitch" && number(s, value) && value >= .125f && value <= 4)
                p.ctl.change(p.song, action::pitch, now, unsigned(30032 * value))??;
            else if ((op == "gain" || op == "fade") && number(token(), value) &&
                     (op == "gain" || number(s, duration)))
                p.ctl.change(p.song, action::gain, now, duration, {value, value})??;
            else
                return fail(error::argument);
            return {};
        };
        auto r = command();
        if (!r)
            std::println("command failed {}", hoshino::reflection::enum_name(r.error().code));
    }
    return {};
}
result<void> run(options o) {
    if (o.list) {
        for (auto &d : rio::wasapi::devices()??)
            std::println("WASAPI {}   {}", utf(d.name), utf(d.id));
        return {};
    }
    auto src = asset(assets::DiscAssetSource::open(o.image))??;
    asset(src.reviewed())??;
    if (o.tracks) {
        for (auto id : sound::music)
            std::println("music {}", id);
        return {};
    }
    player p;
    auto decoded = p.fx.decode(src);
    if (!decoded)
        return fail(error::format);
    p.fx.bind(p.ctl, 0)??;
    if (o.stages) {
        for (unsigned world : {0u, 1u, 0u}) {
            auto old = p.fx.sounds[0].clip;
            p.swap_stage(src, world, true)??;
            if (p.ctl.play({old}, 0))
                return fail(error::stale);
            std::println("checked stage {} bank {}", world, p.fx.bank.generation);
        }
    }
    p.music(src, o.track, o.loop)??;
    if (o.scenario)
        p.script()??;
    if (!o.offline.empty())
        offline(p, o)??;
    else {
        output_device out(p.mix);
        std::jthread thread([&] { out.run(rio::wasapi::serve, o.cfg); });
        auto running = [&] {
            auto state = out.state.load();
            return state == device_state::running || state == device_state::faulted;
        };
        while (!running())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (out.state.load() == device_state::running) {
            auto &d = out.info;
            std::println("{} {} format {} period {} frames ({:.3f} ms) capacity {} latency {} frames conversion {}",
                         hoshino::reflection::enum_name(o.cfg.selected), utf(d.name), hoshino::reflection::enum_name(d.encoding), d.period,
                         d.period / 48., d.capacity, d.latency_frames, d.conversion);
            if (o.scenario) {
                while (out.state.load() == device_state::running && p.ctl.now() < u64(o.seconds) * rate &&
                       !p.bgm.failed()) {
                    p.replies();
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            } else
                (void)interactive(p, src, out, o.loop);
        }
        out.shutdown.request_stop();
        thread.join();
        if (o.stats) {
            auto &t = out.stats;
            timings("mix", t.mixing);
            timings("convert", t.conversion);
            timings("callback", t.compute);
            timings("early", t.early);
            timings("late", t.late);
            std::println("deadline misses {} callbacks {}", t.misses, t.callbacks);
        }
        out.status??;
    }
    if (o.stats)
        counters(p.mix.counters());
    if (p.bgm.failed())
        return fail(error::format);
    p.bgm.stop(p.ctl)??;
    p.ctl.retire_generation(p.fx.bank)??;
    p.mix.quiesce();
    return {};
}
}
export namespace mojo::demo {
int main(int argc, wchar_t **argv) {
    if (argc == 1 || std::wstring_view(argv[1]) == L"--help") {
        std::println(
            "mojo_audio_demo --list-devices | IMAGE [--list-tracks] [--track ID] [--loop] [--stats]\n"
            "  [--backend shared|exclusive --device NAME --buffer-frames N | --offline OUTPUT.wav [--check-stages]]\n"
            "  [--scenario comparison --duration SECONDS]   Default output is live WASAPI shared.");
        return 0;
    }
    auto options = parse(argc, argv);
    auto r = options ? run(*options) : rio::result<void>(std::unexpected(options.error()));
    if (r)
        return 0;
    auto e = r.error();
    std::println("audio failure {} {} native {}", hoshino::reflection::enum_name(e.code), e.where, e.native);
    return 1;
}
}
