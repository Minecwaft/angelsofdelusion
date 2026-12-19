export module mojo.audio_tool;
import std;
import hoshino;
import norma.report;
import mojo.assets;
import mojo.audio_assets;

export namespace mojo::audio_tool {
using namespace norma;
using namespace sound;
struct summary {
    std::string pcm, wav;
    counts stats{};
    std::int64_t sum{};
    size silence{}, rails{};
    int peak{};
};
inline result<summary> convert(descriptor d, const writer &write, bool native, unsigned block = 4096) {
    size output = native ? d.frames() : d.output_frames();
    unsigned rate = native ? (48000 * d.pitch + 2048) / 4096 : 48000;
    auto n = output * d.channels * 2;
    if (n > 0xffffffffull - 36 || !rate || !block || block > 4096)
        return fail(error_code::capacity_exceeded, operation::write);
    summary info{};
    hoshino::lane_hasher wav(0, n + 44), pcm(0, d.frames() * d.channels * 2);
    auto emit = [&](bytes b) -> result<void> {
        wav.feed(b.data(), b.size());
        return write(b);
    };
    unsigned align = d.channels * 2;
    std::array<unsigned, 11> head{
        0x46464952, unsigned(n + 36), 0x45564157,          0x20746d66, 16,         1u | (d.channels << 16),
        rate,       rate * align,     align | (16u << 16), 0x61746164, unsigned(n)};
    emit(std::as_bytes(std::span(head)))??;
    reader decode(d);
    std::array<sample, 8192> input{}, dest{};
    unsigned used = 0;
    std::array<int, 2> previous{};
    size frame_no = 0, phase = 0;
    auto step = native ? 4096u : d.pitch;
    auto flush = [&]() -> result<void> {
        emit(std::as_bytes(std::span(dest).first(used)))??;
        used = 0;
        return {};
    };
    while (frame_no <= d.frames()) {
        unsigned count = decode.pull(std::span(input).first(block * d.channels))??;
        if (!count && frame_no != d.frames())
            return fail(error_code::unexpected_eof, operation::decode, frame_no);
        if (count)
            pcm.feed(input.data(), count * d.channels * 2);
        for (unsigned i = 0; i < std::max(count, 1u); ++i, ++frame_no) {
            std::array<int, 2> next{};
            if (count)
                for (unsigned ch = 0; ch < d.channels; ++ch) {
                    int x = input[i * d.channels + ch];
                    next[ch] = x;
                    info.peak = std::max(info.peak, std::abs(x));
                    info.sum += x;
                    info.silence += x == 0;
                    info.rails += x == 32767 || x == -32768;
                }
            while (phase < frame_no * 4096) {
                int f = int(phase & 4095);
                for (unsigned ch = 0; ch < d.channels; ++ch)
                    dest[used++] = sample((previous[ch] * (4096 - f) + next[ch] * f + 2048) >> 12);
                if (used == dest.size())
                    flush()??;
                phase += step;
            }
            previous = next;
        }
    }
    if (used)
        flush()??;
    info.stats = decode.stats;
    info.pcm = hex(pcm.finish());
    info.wav = hex(wav.finish());
    return info;
}
inline result<void> run(std::span<const std::string> args) {
    auto bad = fail(error_code::invalid_argument, operation::open);
    if (args.size() < 5)
        return bad;
    path target;
    std::string_view command;
    unsigned id = 0;
    bool native = false, overwrite = false;
    for (unsigned i = 2; i < args.size(); ++i) {
        auto &a = args[i];
        if (a == "--overwrite" && !overwrite)
            overwrite = true;
        else if (a == "--source-rate" && !native)
            native = true;
        else if (a == "--output" && target.empty() && i + 1 < args.size())
            target = file_path(args[++i]);
        else if (command.empty() && (a == "--verify" || a == "--list" || a == "--all" || a == "--resource")) {
            command = a;
            if (a == "--resource") {
                if (++i >= args.size())
                    return bad;
                auto &s = args[i];
                auto last = s.data() + s.size();
                auto r = std::from_chars(s.data(), last, id);
                if (!id || r.ptr != last || r.ec != std::errc{})
                    return bad;
            }
        } else
            return bad;
    }
    if (target.empty() || command.empty() || (native && command == "--list"))
        return bad;
    auto input = file_path(args[1]);
    auto guard = open_file(input)??;
    auto src = assets::DiscAssetSource::open(input)??;
    src.reviewed()??;
    auto export_file = [&](descriptor d, const path &dest) -> result<summary> {
        summary out{};
        norma::publish_file(dest, overwrite, [&](const writer &sink) -> result<void> {
            out = convert(d, sink, native)??;
            return {};
        })??;
        return out;
    };
    if (id) {
        export_file(sound::open(src, id)??, target)??;
        return {};
    }
    auto report = target;
    if (command == "--all") {
        std::error_code ec;
        std::filesystem::create_directories(target, ec);
        if (ec)
            return fail(error_code::io_failure, operation::write);
        report /= "manifest.txt";
    }
    norma::publish_file(report, overwrite, [&](const writer &sink) -> result<void> {
        report_text w(sink);
        w.line("MOJO AUDIO   Type 29   XXH3-128   Duration at original pitch   Loop policy unresolved");
        w.line(native ? "Source frames with rounded integer WAV rate" : "WAV conversion at 48000 Hz");
        unsigned total = 0;
        for (unsigned i = 0; i < src.archive.slots.size(); ++i) {
            auto rid = i + src.archive.first;
            auto rec = src.lookup(rid);
            if (!rec || rec->type != 29)
                continue;
            auto d = sound::open(src, rid)??;
            bool known = std::find(std::begin(music), std::end(music), rid) != std::end(music);
            w.row(
                "RESOURCE_{:04}   {:20} flags {:2}  {} ch  pitch {}/4096  {:8} frames  {:8.3f} s  start {}  bytes/ch {}",
                rid,
                known          ? "CONFIRMED music"
                : d.streamed() ? "UNKNOWN stream"
                               : "INFERRED effect",
                d.flags, d.channels, d.pitch, d.frames(), double(d.frames()) * 4096 / (48000 * d.pitch), d.start,
                d.channel_bytes);
            if (command != "--list") {
                summary info{};
                if (command == "--all")
                    info = export_file(d, target / file_path(std::format("RESOURCE_{:04}.wav", rid)))
                               ??;
                else {
                    auto discard = [](bytes) -> result<void> { return {}; };
                    info = convert(d, discard, native)??;
                    auto alternate = convert(d, discard, native, 317)??;
                    if (alternate.pcm != info.pcm || alternate.wav != info.wav)
                        return fail(error_code::checksum_mismatch, operation::decode, rid);
                }
                w.row("  stored {}   pcm {}   wav {}", hex(xxh128(d.input, w.scratch)??), info.pcm,
                      info.wav);
                w.row("  peak {}   rail hits {}   zero samples {}   DC {:.6f}", info.peak, info.rails, info.silence,
                      double(info.sum) / (d.frames() * d.channels * 32768.0));
                w.row("  predictors {}   flags {}", info.stats.predictors, info.stats.flags);
                w.row("  shifts {}", info.stats.shifts);
            }
            auto raw = d.input.load<48>(0)??;
            auto words = std::bit_cast<std::array<unsigned, 12>>(raw);
            w.row("  header LE32 {}   unknown +8 +12 +20..47   final bytes/ch {}", words,
                  (d.channel_bytes - 1) % chunk + 1);
            ++total;
        }
        if (total != 86)
            return fail(error_code::inconsistent_metadata, operation::archive, 0, 86, total);
        w.row("STATUS   COMPLETE   {} resources", total);
        return w.finish();
    })??;
    return {};
}
}
