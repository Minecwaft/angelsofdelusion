export module norma:vag;
import std;
import hoshino;
import :source;
import :binary;
import :limits;
import :error;

export namespace norma {
// SPU2 4-bit ADPCM, the sample format of VAG files and of PS2 sound banks. A 16-byte frame holds
// a predictor/shift byte, a flag byte (loop start, loop end, terminator) and 28 nibbles.
namespace spu2 {
using sample = std::int16_t;
struct history {
    sample last{}, older{};
    bool operator==(const history &) const = default;
};
struct frame {
    std::array<sample, 28> pcm;
    unsigned flag;
};
enum class invalid { short_frame, predictor, shift, flag };
// Decodes one frame and advances the channel's predictor history.
[[=hoshino::hot]] inline hoshino::result<frame, invalid> decode_frame(bytes data, history &h) noexcept {
    if (data.size() < 16)
        return std::unexpected(invalid::short_frame);
    constexpr int coeff[][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};
    auto code = std::to_integer<unsigned>(data[0]), filter = code >> 4, shift = code & 15;
    if (filter > 4)
        return std::unexpected(invalid::predictor);
    if (shift > 12)
        return std::unexpected(invalid::shift);
    frame out{};
    out.flag = std::to_integer<unsigned>(data[1]);
    if (out.flag > 7)
        return std::unexpected(invalid::flag);
    for (unsigned i = 0; i < 28; ++i) {
        int nibble = (std::to_integer<int>(data[2 + i / 2]) >> (4 * (i % 2))) & 15;
        int residual = ((nibble >= 8 ? nibble - 16 : nibble) * 4096) >> shift;
        int prediction = (h.last * coeff[filter][0] + h.older * coeff[filter][1] + 32) >> 6;
        h.older = h.last;
        h.last = sample(std::clamp(residual + prediction, -32768, 32767));
        out.pcm[i] = h.last;
    }
    return out;
}
}
class vag {
    source data_;
    unsigned version_, rate_, length_;
    std::array<char, 16> name_{};

  public:
    struct [[=on_disc{16}]] metadata {
        [[=big_endian{}]] unsigned version;
        [[=big_endian{}]] unsigned reserved;
        [[=big_endian{}]] unsigned length;
        [[=big_endian{}]] unsigned rate;
    };
    [[=hoshino::pure]] static constexpr bool valid_frames(metadata m, size available) noexcept {
        return m.rate && m.length && !(m.length % 16) && available >= 48 && m.length <= available - 48;
    }
    struct loop {
        unsigned start, end;
    };
    static result<vag> open(source s, limits lim = {}) {
        auto h = s.load<48>()??;
        if (text_view(h).substr(0, 4) != "VAGp")
            return fail(error_code::invalid_signature, operation::vag, s.origin());
        vag a;
        auto fields = cursor(bytes(h).subspan(4)).record<metadata>()??;
        a.version_ = fields.version;
        const bool known = match (a.version_) -> bool {
            case 2 or 3 or 0x20 => true;
            case _ => false;
        };
        if (!known || fields.reserved || h[30] > std::byte{1})
            return fail(error_code::unsupported_feature, operation::vag, s.origin() + 4);
        a.length_ = fields.length;
        a.rate_ = fields.rate;
        if (!valid_frames(fields, s.length()))
            return fail(error_code::invalid_header, operation::vag, s.origin() + 12);
        if (a.length_ > lim.source_bytes)
            return fail(error_code::capacity_exceeded, operation::vag);
        std::memcpy(a.name_.data(), h.data() + 32, 16);
        a.data_ = s;
        return a;
    }
    unsigned version() const { return version_; }
    unsigned sample_rate() const { return rate_; }
    unsigned frame_count() const { return length_ / 16; }
    size sample_capacity() const { return size(frame_count()) * 28; }
    size padding() const { return data_.length() - 48 - length_; }
    std::string_view name() const {
        auto s = std::string_view(name_.data(), 16);
        return s.substr(0, s.find(char{}));
    }
    result<source> payload() const { return data_.subrange({48, length_}); }
    result<source> frame(unsigned index) const {
        if (index >= frame_count())
            return fail(error_code::out_of_bounds, operation::vag, index);
        return data_.subrange({48 + size(index) * 16, 16});
    }
    result<unsigned> flags(unsigned i) const {
        auto f = frame(i)??;
        auto b = f.load<2>()??;
        return std::to_integer<unsigned>(b[1]);
    }
    result<std::optional<loop>> markers(buffer scratch, reader_stats *stats = nullptr) const {
        const auto chunk = scratch.size() / 16 * 16;
        if (!chunk)
            return fail(error_code::insufficient_buffer, operation::vag, data_.origin() + 48, 16, scratch.size());
        auto audio = payload()??;
        if (stats)
            stats->scratch_peak = std::max<size>(stats->scratch_peak, std::min<size>(chunk, length_));
        std::optional<unsigned> start;
        std::optional<loop> found;
        // Read whole frames and stop requesting data at the first terminator.
        for (size pos = 0; pos < length_; pos += chunk) {
            auto block = scratch.first(std::min<size>(chunk, length_ - pos));
            audio.read_exact(pos, block, stats)??;
            for (size j = 1; j < block.size(); j += 16) {
                const auto code = std::to_integer<unsigned>(block[j]);
                const auto i = unsigned((pos + j) / 16);
                auto bad = fail(error_code::inconsistent_metadata, operation::vag, audio.origin() + pos + j);
                if (code == 7) {
                    if (start)
                        return fail(error_code::inconsistent_metadata, operation::vag, audio.origin());
                    return found;
                }
                if (code & 4) {
                    if (start || found)
                        return bad;
                    start = i;
                }
                if ((code & 3) == 3) {
                    if (!start)
                        return bad;
                    found = loop{*start, i};
                    start.reset();
                }
            }
        }
        if (start)
            return fail(error_code::inconsistent_metadata, operation::vag, audio.origin());
        return found;
    }
};
}
