export module norma:tim2;
import std;
import hoshino;
import :source;
import :binary;
import :limits;
import :error;

export namespace norma {
// GS pixel storage helpers for PS2 textures (TIM2 and title formats alike).
namespace gs {
// PSMCT16: 5:5:5 colour plus a 1-bit alpha, expanded to RGBA8 with the top bits replicated.
[[=hoshino::pure]] constexpr std::array<std::byte, 4> rgba8_from_psmct16(unsigned v) noexcept {
    auto c = [&](unsigned j) {
        auto x = (v >> (5 * j)) & 31;
        return std::byte((x << 3) | (x >> 2));
    };
    return {c(0), c(1), c(2), std::byte(v & 32768 ? 255 : 0)};
}
// CSM1 stores a 256-entry CLUT in 8-colour blocks with blocks 1-2 swapped in every 32 entries.
[[=hoshino::pure]] constexpr unsigned csm1_index(unsigned k) noexcept {
    return (k & ~24u) | ((k & 8) << 1) | ((k & 16) >> 1);
}
// Byte offset of texel (x, y) of a PSMT8 image uploaded as PSMCT32 in 16x8 transfer rows: the
// layout that results when a title moves 8-bit textures with 32-bit transfers. `pitch` is the
// transfer width in bytes and must be a multiple of 16.
[[=hoshino::pure]] constexpr std::size_t psmt8_swizzled(std::size_t x, std::size_t y, std::size_t pitch) noexcept {
    const std::size_t row = ((y & 12) >> 1) + (y & 1), swap = (y + 2) & 4;
    return (y & ~std::size_t{15}) * pitch + 2 * (x & ~std::size_t{15}) + row * pitch * 2 + ((x + swap) & 7) * 4 +
           ((y >> 1) & 1) + ((x >> 2) & 2);
}
// Expands `width` x `height` PSMT8 texels through a CSM1 RGBA8 palette.
inline void expand_psmt8(std::span<const std::byte> pixels, std::size_t pitch, std::size_t width, std::size_t height,
                         std::span<const std::byte, 1024> palette, std::span<std::byte> dest, bool swizzled) noexcept {
    for (std::size_t y = 0; y < height; ++y)
        for (std::size_t x = 0; x < width; ++x) {
            const auto at = swizzled ? psmt8_swizzled(x, y, pitch) : y * pitch + x;
            const auto index = csm1_index(std::to_integer<unsigned>(pixels[at]));
            std::memcpy(dest.data() + 4 * (y * width + x), palette.data() + 4 * index, 4);
        }
}
}
struct [[=on_disc{48}]] picture_info {
    unsigned total, palette_bytes, image_bytes;
    std::uint16_t header, colors;
    std::uint8_t format, levels, palette, encoding;
    std::uint16_t width, height;
    size tex0, tex1;
    unsigned flags, clut;
};
static_assert(sizeof(picture_info) == 48 && alignof(picture_info) <= 64);
class tim2 {
    struct entry {
        picture_info info;
        size offset;
    };
    source data_;
    std::vector<entry> entries_;
    // The GS pixel storage behind each TIM2 image type: bits per pixel and,
    // for the indexed types, the smallest palette.
    struct encoding_traits {
        unsigned bits, min_colors;
    };
    static constexpr std::optional<encoding_traits> encoding_of(unsigned encoding) noexcept {
        return match (encoding) -> std::optional<encoding_traits> {
            case 1 => encoding_traits{16, 0};  // PSMCT16
            case 2 => encoding_traits{24, 0};  // PSMCT24
            case 3 => encoding_traits{32, 0};  // PSMCT32
            case 4 => encoding_traits{4, 16};  // PSMT4
            case 5 => encoding_traits{8, 256}; // PSMT8
            case _ => std::nullopt;
        };
    }
    static constexpr size minimum(picture_info p, unsigned level) {
        size w = std::max(1, p.width >> level), h = std::max(1, p.height >> level);
        return (w * h * encoding_of(p.encoding)->bits + 7) / 8;
    }

  public:
    [[=hoshino::pure]] static constexpr bool valid_storage(picture_info p, size available) noexcept {
        return encoding_of(p.encoding) && p.width && p.height && p.header >= 48 &&
               p.total <= available && size(p.header) + p.image_bytes + p.palette_bytes <= p.total &&
               minimum(p, 0) <= p.image_bytes;
    }
    class view {
        source data_;
        picture_info info_;
        friend class tim2;
        view(source s, picture_info p) : data_(s), info_(p) {}

      public:
        picture_info info() const { return info_; }
        result<source> image_payload() const { return data_.subrange({info_.header, info_.image_bytes}); }
        result<source> palette_payload() const {
            return data_.subrange({size(info_.header) + info_.image_bytes, info_.palette_bytes});
        }
        result<source> level(unsigned i) const {
            if (i >= info_.levels)
                return fail(error_code::out_of_bounds, operation::tim2, i);
            if (info_.levels == 1)
                return image_payload();
            if (info_.header < 64 + 4 * info_.levels)
                return fail(error_code::unsupported_feature, operation::tim2, data_.origin() + 48);
            size pos = 0;
            for (unsigned j = 0; j <= i; ++j) {
                auto b = data_.load<4>(64 + 4 * j)??;
                size n = hoshino::load_le<unsigned>(b, 0);
                if (!byte_range{pos, n}.fits(info_.image_bytes) || n < minimum(info_, j))
                    return fail(error_code::invalid_extent, operation::tim2, data_.origin() + 64 + 4 * j);
                if (j == i)
                    return data_.subrange({info_.header + pos, n});
                pos += n;
            }
            return fail(error_code::out_of_bounds, operation::tim2, i);
        }
    };
    static result<tim2> open(source s, limits lim = {}) {
        using enum error_code;
        auto b = s.load<16>()??;
        if (text_view(b).substr(0, 4) != "TIM2")
            return fail(invalid_signature, operation::tim2, s.origin());
        if (b[4] != std::byte{4} || b[5] > std::byte{1})
            return fail(unsupported_format, operation::tim2, s.origin() + 4);
        auto count = hoshino::load_le<std::uint16_t>(b, 6);
        if (!count)
            return fail(invalid_header, operation::tim2, s.origin() + 6);
        if (count > lim.pictures || count * sizeof(entry) > lim.metadata)
            return fail(capacity_exceeded, operation::tim2);
        size alignment = b[5] == std::byte{1} ? 128 : 16;
        size pos = alignment;
        tim2 t;
        t.data_ = s;
        t.entries_.reserve(count);
        for (unsigned i = 0; i < count; ++i) {
            auto raw = s.load<48>(pos)??;
            auto p = cursor(raw).record<picture_info>()??;
            auto bad = fail(invalid_extent, operation::tim2, s.origin() + pos, 0, 0, i);
            const auto encoding = encoding_of(p.encoding);
            if (!encoding || !p.levels || p.levels > 7)
                return fail(unsupported_feature, operation::tim2, s.origin() + pos + 17);
            if (!valid_storage(p, s.length() - pos))
                return bad;
            auto color = p.palette & 63;
            if (encoding->min_colors) {
                if (color < 1 || color > 3 || p.colors < encoding->min_colors ||
                    p.palette_bytes < unsigned(p.colors) * (color + 1))
                    return bad;
            } else if (p.colors || p.palette_bytes)
                return bad;
            if (p.levels > 1) {
                if (p.header < 64)
                    return bad;
                if (p.header >= 64 + 4 * p.levels) {
                    auto sub = s.subrange({pos, p.total})??;
                    view(sub, p).level(p.levels - 1)??;
                }
            }
            t.entries_.push_back({p, pos});
            const size mask = alignment - 1;
            pos += p.total; // valid_storage bounded this sum by the source length.
            if (pos > ~size{} - mask) return fail(integer_overflow, operation::tim2, pos);
            pos = (pos + mask) & ~mask;
        }
        return t;
    }
    unsigned count() const { return unsigned(entries_.size()); }
    result<view> picture(unsigned i) const {
        if (i >= count())
            return fail(error_code::out_of_bounds, operation::tim2, i);
        auto &e = entries_[i];
        auto sub = data_.subrange({e.offset, e.info.total})??;
        return view(sub, e.info);
    }
};
}
