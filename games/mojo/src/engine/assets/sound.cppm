export module mojo.audio_assets;
import std;
import hoshino;
import norma;
import mojo.assets;

export namespace mojo::sound {
using namespace norma;
// Sound resources are SPU2 ADPCM (norma::spu2) in Mojo's own container.
using spu2::sample, spu2::history, spu2::frame, spu2::decode_frame;
inline constexpr unsigned music[]{3570, 3575, 3581, 3578, 3576, 3582, 3579, 3577, 3583, 3580, 3572, 3574};
inline constexpr unsigned chunk = 32768;
struct descriptor {
    source input;
    unsigned id, flags, pitch, channels, channel_bytes, start;
    bool streamed() const { return flags == 17; }
    size frames() const { return size(channel_bytes / 16 - 1) * 28; }
    size output_frames() const { return (frames() * 4096 + pitch - 1) / pitch; }
    static result<descriptor> parse(source s, unsigned id) {
        struct header {
            [[=hoshino::at{0}]] unsigned flags;
            unsigned pitch;
            [[=hoshino::at{16}]] unsigned length;
        };
        auto [flags, pitch, length] = cursor(s.load<48>(0)??).record<header>()??;
        if ((flags != 0 && flags != 1 && flags != 17) || !pitch || pitch > 0x3fff || !length)
            return fail(error_code::invalid_header, operation::decode, 0, 0, flags, id);
        unsigned channels = 1 + (flags & 1), start = flags == 17 ? 2048 : 48;
        unsigned each = flags == 17 ? length / 2 : length;
        if ((flags == 17 && length % 2) || each < 32 || each % 16 ||
            !byte_range{start, size(each) * channels}.fits(s.length()))
            return fail(error_code::invalid_extent, operation::decode, 16, s.length(), length, id);
        return descriptor{s, id, flags, pitch, channels, each, start};
    }
};
inline result<descriptor> open(const assets::DiscAssetSource &src, unsigned id) {
    auto r = src.lookup(id)??;
    if (r.type != 29 || r.flags)
        return fail(error_code::unsupported_format, operation::archive, r.offset, 29, r.type, id);
    return descriptor::parse(src.archive.stored(r)??, id);
}
struct counts {
    std::array<unsigned, 5> predictors{};
    std::array<unsigned, 8> flags{};
    std::array<unsigned, 13> shifts{};
};
class reader {
    descriptor d;
    std::array<std::byte, 2 * chunk> cache{};
    std::array<history, 2> state{};
    std::array<frame, 2> current{};
    unsigned position{}, cached{}, cursor_in_frame = 28;
    bool ended{};
    result<void> refill() {
        cached = std::min(chunk, d.channel_bytes - position);
        for (unsigned ch = 0; ch < d.channels; ++ch) {
            size offset = d.streamed() ? size(position) * 2 + ch * cached : size(ch) * d.channel_bytes + position;
            d.input.read_exact(d.start + offset, buffer(cache).subspan(ch * chunk, cached))??;
        }
        return {};
    }
    result<void> next() {
        if (position >= d.channel_bytes)
            return fail(error_code::unexpected_eof, operation::decode, position);
        if (position % chunk == 0)
            refill()??;
        bool terminal = position + 16 == d.channel_bytes;
        unsigned expected = terminal ? 7 : d.streamed() ? 2 : position + 32 == d.channel_bytes ? 1 : 0;
        for (unsigned ch = 0; ch < d.channels; ++ch) {
            auto raw = bytes(cache).subspan(ch * chunk + position % chunk, 16);
            auto next_history = state[ch];
            auto f = decode_frame(raw, next_history);
            if (!f || f->flag != expected)
                return fail(error_code::invalid_record, operation::decode, position, expected,
                            std::to_integer<unsigned>(raw[1]), d.id);
            if (!terminal)
                state[ch] = next_history;
            ++stats.flags[expected];
            ++stats.predictors[std::to_integer<unsigned>(raw[0]) >> 4];
            ++stats.shifts[std::to_integer<unsigned>(raw[0]) & 15];
            current[ch] = *f;
        }
        position += 16;
        ended = terminal;
        cursor_in_frame = 0;
        return {};
    }

  public:
    counts stats{};
    explicit reader(descriptor desc) : d(desc) {}
    void rewind() {
        position = 0;
        cursor_in_frame = 28;
        ended = false;
        state = {};
        stats = {};
    }
    auto histories() const { return state; }
    // Return frames per channel. Each channel keeps independent predictor history.
    result<unsigned> pull(std::span<sample> out) {
        if (out.size() % d.channels || out.size() > ~0u)
            return fail(error_code::invalid_argument, operation::decode);
        unsigned written = 0;
        while (!ended && written < out.size()) {
            if (cursor_in_frame == 28)
                next()??;
            if (ended)
                break;
            for (unsigned ch = 0; ch < d.channels; ++ch)
                out[written++] = current[ch].pcm[cursor_in_frame];
            ++cursor_in_frame;
        }
        if (!ended && cursor_in_frame == 28 && position + 16 == d.channel_bytes)
            next()??;
        return written / d.channels;
    }
    result<void> seek(size frame_number) {
        if (frame_number > d.frames())
            return fail(error_code::out_of_bounds, operation::decode, frame_number);
        rewind();
        std::array<sample, 1024> discard;
        while (frame_number) {
            auto n = std::min<size>(512, frame_number);
            auto got = pull(std::span(discard).first(n * d.channels))??;
            if (!got)
                return fail(error_code::unexpected_eof, operation::decode);
            frame_number -= got;
        }
        return {};
    }
};
}
