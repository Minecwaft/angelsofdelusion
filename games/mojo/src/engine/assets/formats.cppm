export module mojo.formats;
import std;
import norma;
import hoshino;

export namespace mojo::assets {
using namespace norma;
struct Layer {
    bytes header, cells;
    unsigned width, height, stride;
    result<unsigned> cell(unsigned plane, unsigned x, unsigned y) const {
        if (plane >= 5 || x >= width || y >= height)
            return fail(error_code::out_of_bounds, operation::decode);
        return std::to_integer<unsigned>(cells[size(plane) * stride + size(y) * width + x]);
    }
};
struct Grid {
    bytes header, tail;
    std::vector<Layer> layers;
    static result<Grid> parse(bytes data) {
        cursor c(data);
        Grid grid{};
        grid.header = c.read_bytes(300)??;
        struct counts {
            [[=hoshino::at{92}]] unsigned layers;
            [[=hoshino::at{96}]] unsigned platforms;
        };
        auto [n, extra] = cursor(grid.header).record<counts>()??;
        if (n > 65535 || n > c.remaining() / 36)
            return fail(error_code::invalid_header, operation::decode, 92);
        for (unsigned i = 0; i < n; ++i) {
            auto h = c.read_bytes(36)??;
            struct extent {
                [[=hoshino::at{24}]] unsigned width;
                unsigned height, stride;
            };
            auto [w, height, stride] = cursor(h).record<extent>()??;
            if (!w || !height || ((size(w) * height + 3) & ~size(3)) != stride)
                return fail(error_code::invalid_record, operation::decode, c.position() - 12);
            grid.layers.push_back({h, c.read_table(5, stride)??, w, height, stride});
        }
        grid.tail = c.read_table(extra, 216)??;
        if (c.remaining())
            return fail(error_code::invalid_extent, operation::decode, c.position());
        return grid;
    }
};
inline std::string_view label(bytes field) {
    auto s = text_view(field);
    return s.substr(0, s.find('\0'));
}
struct ObjectSet {
    std::string_view name;
    unsigned kind;
    bytes instances;
    result<std::array<float, 9>> transform(unsigned i) const {
        if (i >= instances.size() / 36)
            return fail(error_code::out_of_bounds, operation::decode, i);
        std::array<float, 9> values{};
        std::memcpy(values.data(), instances.data() + 36ull * i, 36);
        return values;
    }
};
struct Objects {
    std::string_view file, source_suffix;
    std::vector<ObjectSet> sets;
    static result<Objects> parse(bytes data) {
        cursor c(data);
        Objects o{};
        o.file = label(c.read_bytes(32)??);
        auto path = label(c.read_bytes(256)??);
        if (auto p = path.find("World "); p != path.npos)
            o.source_suffix = path.substr(p);
        auto count = c.read_le<unsigned>()??;
        c.advance(4)??; // Serialized pointer slots have no host meaning.
        c.read_table(count, 4)??;
        if (count > 65535 || count > c.remaining() / 44)
            return fail(error_code::invalid_record, operation::decode, 288);
        for (unsigned i = 0; i < count; ++i) {
            auto name = label(c.read_bytes(32)??);
            auto n = c.read_le<unsigned>()??;
            auto kind = c.read_le<unsigned>()??;
            c.advance(4)??;
            o.sets.push_back({name, kind, c.read_table(n, 36)??});
        }
        if (c.remaining())
            return fail(error_code::invalid_extent, operation::decode, c.position());
        return o;
    }
};
struct Texture {
    unsigned width, height, pitch, psm, flags;
    bytes pixels, palette;
    static result<Texture> parse(bytes data, bytes external_clut = {}) {
        cursor c(data);
        // The 64-byte header: transfer size, pitch and PSM, flags, then TEX0.TW/TH at +28.
        struct header {
            [[=hoshino::at{0}]] std::uint16_t width;
            std::uint16_t height, pitch, psm;
            [[=hoshino::at{16}]] unsigned flags;
            [[=hoshino::at{28}]] std::uint8_t tw;
            std::uint8_t th;
        };
        auto h = cursor(c.read_bytes(64)??).record<header>()??;
        unsigned w = h.width, height = h.height, pitch = h.pitch, psm = h.psm, flags = h.flags;
        unsigned bpp = psm == 0 ? 4 : psm == 2 ? 2 : psm == 19 ? 1 : 0;
        if (!bpp || (psm == 19 ? flags != 129 : flags != 0 && flags != 4 && flags != 8))
            return fail(error_code::unsupported_format, operation::decode, 6, 0, psm);
        if (!w || !height || pitch != w * bpp || size(w) * height > limits{}.expansion / 4)
            return fail(error_code::invalid_header, operation::decode);
        auto pixels = c.read_table(pitch, height)??;
        bytes palette{};
        if (psm == 19) {
            // TEX0.TW/TH (+28) size the sampled area, even for padded 16x8 transfers.
            // Only a zero pair means unspecified. The disc has no one-texel axes.
            unsigned tw = h.tw, th = h.th;
            if (tw || th) {
                if (!tw || !th || tw>15 || th>15 || (1u<<tw)>w || (1u<<th)>height)
                    return fail(error_code::invalid_header,operation::decode,28);
                w = 1u<<tw;
                height = 1u<<th;
            }
            cursor clut(external_clut.empty() ? data.subspan(c.position()) : external_clut);
            auto entries = clut.read_le<unsigned>()??;
            clut.advance(8)??;
            auto stride = clut.read_le<unsigned>()??;
            if (entries != 256 || stride != 4)
                return fail(error_code::invalid_header, operation::decode, c.position());
            palette = clut.read_table(entries, stride)??;
        }
        return Texture{w, height, pitch, psm, flags, pixels, palette};
    }
    result<void> rgba8(buffer dest, bool preview = true) const {
        size count = size(width) * height;
        if (!count || count > dest.size() / 4 || (psm != 0 && psm != 2 && psm != 19) ||
            (psm == 19 ? palette.size()!=1024 || pitch<width || pixels.size()<size(pitch)*height ||
                         pixels.size()%pitch!=0 : pixels.size()!=count*(psm==0 ? 4 : 2)))
            return fail(error_code::insufficient_buffer, operation::decode);
        if (psm == 0)
            std::memcpy(dest.data(), pixels.data(), count * 4);
        else if (psm == 2) {
            for (size i = 0; i < count; ++i) {
                const auto c = gs::rgba8_from_psmct16(hoshino::load_le<std::uint16_t>(pixels, i * 2));
                std::memcpy(dest.data() + 4 * i, c.data(), 4);
            }
            return {};
        } else {
            // The game's PSMT8 images arrive in 16x8 GS transfer rows.
            const bool swizzled = pitch%16==0 && (pixels.size()/pitch)%8==0;
            gs::expand_psmt8(pixels, pitch, width, height, palette.first<1024>(), dest, swizzled);
        }
        if (preview)
            for (size i = 3; i < count * 4; i += 4)
                dest[i] = std::byte(std::min(255u, 2u * std::to_integer<unsigned>(dest[i])));
        return {};
    }
};
}
