export module norma.mpeg2;
import std;
import hoshino;
import norma;
export import :tables;
export import :kernels;

export namespace norma::mpeg2 {
using u8 = std::uint8_t;

enum class picture_type : u8 { intra = 1, predicted = 2, bidirectional = 3 };
// A decoded frame in display order. Valid until the next call to decoder::next().
struct picture {
    const u8 *y, *u, *v;
    std::ptrdiff_t y_stride, c_stride;
    unsigned width, height, temporal_reference;
    picture_type type;
    bool progressive;
    kernels::planes planes() const noexcept { return {y, u, v, y_stride, c_stride, width, height, !progressive}; }
};
[[=hoshino::hot]] inline result<void> to_rgba(const picture &p, std::span<std::byte> out) noexcept {
    if (out.size() != std::size_t(p.width) * p.height * 4)
        return fail(error_code::insufficient_buffer, operation::mpeg2, 0, std::size_t(p.width) * p.height * 4, out.size());
    kernels::to_rgba(p.planes(), reinterpret_cast<u8 *>(out.data()));
    return {};
}

class decoder {
    static constexpr int pad = 48, cpad = pad / 2; // border replicated around reference frames
    struct frame {
        u8 *y{}, *u{}, *v{};
        unsigned temporal_reference{};
        picture_type type{};
        bool progressive{};
    };
    struct bits {
        const u8 *data{};
        std::size_t size{}, pos{}; // pos in bits
        [[=hoshino::hot]] std::uint64_t peek64() const noexcept {
            std::size_t byte = pos >> 3;
            std::uint64_t w = 0;
            if (byte + 8 <= size) {
                std::memcpy(&w, data + byte, 8);
                w = std::byteswap(w);
            } else
                for (std::size_t i = 0; i < 8; ++i)
                    w = w << 8 | (byte + i < size ? data[byte + i] : 0u);
            return w << (pos & 7);
        }
        // n in [1, 32]
        [[=hoshino::hot]] std::uint32_t peek(unsigned n) const noexcept { return std::uint32_t(peek64() >> (64 - n)); }
        [[=hoshino::hot]] std::uint32_t get(unsigned n) noexcept {
            auto v = peek(n);
            pos += n;
            return v;
        }
        [[=hoshino::hot]] bool bit() noexcept { return get(1); }
        [[=hoshino::hot]] bool overrun(std::size_t limit) const noexcept { return pos > limit * 8; }
    };
    struct macroblock_motion {
        u8 flags{}, motion_type{};
        int mv[2][2][2]{};        // [r][s][t]
        u8 field_select[2][2]{}; // [r][s]
    };

    unsigned width_{}, height_{}, mb_width_{}, mb_height_{};
    std::ptrdiff_t ls_{}, cs_{};
    std::size_t luma_bytes_{}, chroma_bytes_{};
    hoshino::memory::fixed_array<u8> memory_;
    frame frames_[3];
    int older_ = -1, newer_ = -1, pending_ = -1; // reference frames; reference awaiting display
    const u8 *stream_{};
    std::size_t size_{}, cursor_{};
    bool sequence_{}, ended_{};
    std::array<u8, 64> intra_q_{}, non_intra_q_{};
    picture_type type_ = picture_type::intra;
    unsigned temporal_{}, f_code_[2][2]{}, dc_precision_{}, structure_{};
    bool frame_pred_{}, concealment_{}, q_scale_type_{}, intra_vlc_{}, alternate_{}, progressive_frame_{},
        progressive_sequence_{}, have_extension_{};
    unsigned quant_code_{};
    int dc_pred_[3]{};
    int pmv_[2][2][2]{};
    macroblock_motion last_{};
    unsigned decoded_{};
    std::array<std::uint64_t, (1920 / 16) * (1152 / 16) / 64 + 1> covered_{}; // macroblocks decoded in this picture
    bool missing_forward_{}; // a B picture before the first two references asked for forward prediction
    alignas(64) std::int16_t block_[64]{};
    unsigned rows_{}; // rows of block_ that hold nonzero coefficients
    picture shown_{};

    static auto bad(std::size_t at, error_code c = error_code::invalid_encoding) noexcept {
        return fail(c, operation::mpeg2, at);
    }

  public:
    static result<decoder> open(unsigned width, unsigned height) {
        if (!width || !height || width % 16 || height % 16 || width > 1920 || height > 1152)
            return fail(error_code::unsupported_feature, operation::mpeg2, 0, 0, std::size_t(width) << 16 | height);
        decoder d;
        d.width_ = width;
        d.height_ = height;
        d.mb_width_ = width / 16;
        d.mb_height_ = height / 16;
        d.ls_ = width + 2 * pad;
        d.cs_ = width / 2 + 2 * cpad;
        d.luma_bytes_ = std::size_t(d.ls_) * (height + 2 * pad);
        d.chroma_bytes_ = std::size_t(d.cs_) * (height / 2 + 2 * cpad);
        std::size_t total = 3 * (d.luma_bytes_ + 2 * d.chroma_bytes_) + 64;
        d.memory_ = hoshino::memory::fixed_array<u8>(total);
        if (!d.memory_)
            return fail(error_code::capacity_exceeded, operation::mpeg2, 0, total);
        std::memset(d.memory_.get(), 128, total);
        u8 *p = d.memory_.get();
        for (auto &f : d.frames_) {
            f.y = p + pad * d.ls_ + pad;
            p += d.luma_bytes_;
            f.u = p + cpad * d.cs_ + cpad;
            p += d.chroma_bytes_;
            f.v = p + cpad * d.cs_ + cpad;
            p += d.chroma_bytes_;
        }
        return d;
    }
    // The elementary stream must outlive the decoder's use of it; nothing is copied.
    void feed(std::span<const std::byte> stream) noexcept {
        stream_ = reinterpret_cast<const u8 *>(stream.data());
        size_ = stream.size();
        cursor_ = 0;
        older_ = newer_ = pending_ = -1;
        sequence_ = ended_ = false;
    }
    unsigned width() const noexcept { return width_; }
    unsigned height() const noexcept { return height_; }

  private:
    picture view(int i) const noexcept {
        auto &f = frames_[i];
        return {f.y, f.u, f.v, ls_, cs_, width_, height_, f.temporal_reference, f.type, f.progressive};
    }

    // A reader that sees the stream up to `limit` (exclusive) and zeros beyond it.
    bits reader(std::size_t at, std::size_t limit) const noexcept { return {stream_, std::min(limit, size_), at * 8}; }
    bits reader(std::size_t at) const noexcept { return reader(at, size_); }
    // Marks a macroblock decoded; a second slice covering it is an error.
    [[=hoshino::hot]] bool cover(unsigned address) noexcept {
        auto &w = covered_[address / 64];
        auto bit = std::uint64_t(1) << (address % 64);
        if (w & bit)
            return false;
        w |= bit;
        ++decoded_;
        return true;
    }

    result<void> sequence_header(std::size_t at) noexcept {
        auto b = reader(at + 4);
        unsigned w = b.get(12), h = b.get(12);
        b.get(4); // aspect ratio
        unsigned rate = b.get(4);
        b.get(18);
        if (!b.bit())
            return bad(at, error_code::invalid_header);
        b.get(10);
        b.bit(); // constrained parameters
        if ((w + 15) / 16 != mb_width_ || (h + 15) / 16 != mb_height_ || !rate)
            return fail(error_code::unsupported_feature, operation::mpeg2, at, std::size_t(width_) << 16 | height_,
                        std::size_t(w) << 16 | h);
        // Matrices arrive in zigzag order whatever the picture's scan.
        if (b.bit())
            for (unsigned i = 0; i < 64; ++i)
                intra_q_[tables::zigzag[i]] = u8(b.get(8));
        else
            intra_q_ = tables::default_intra;
        if (b.bit())
            for (unsigned i = 0; i < 64; ++i)
                non_intra_q_[tables::zigzag[i]] = u8(b.get(8));
        else
            non_intra_q_.fill(16);
        for (unsigned i = 0; i < 64; ++i)
            if (!intra_q_[i] || !non_intra_q_[i])
                return bad(at, error_code::invalid_header);
        if (b.overrun(size_))
            return bad(at, error_code::unexpected_eof);
        sequence_ = true;
        have_extension_ = false;
        return {};
    }

    result<void> extension(std::size_t at) noexcept {
        auto b = reader(at + 4);
        unsigned id = b.get(4);
        match (id) {
        case 1 => { // sequence extension
            b.get(8);  // profile and level
            progressive_sequence_ = b.bit();
            unsigned chroma = b.get(2), hx = b.get(2), vx = b.get(2);
            if (chroma != 1)
                return fail(error_code::unsupported_feature, operation::mpeg2, at, 1, chroma);
            if (hx || vx)
                return fail(error_code::unsupported_feature, operation::mpeg2, at);
            have_extension_ = true;
        }
        case 8 => { // picture coding extension
            for (auto &s : f_code_)
                for (auto &t : s)
                    t = b.get(4);
            dc_precision_ = b.get(2);
            structure_ = b.get(2);
            b.bit(); // top_field_first
            frame_pred_ = b.bit();
            concealment_ = b.bit();
            q_scale_type_ = b.bit();
            intra_vlc_ = b.bit();
            alternate_ = b.bit();
            b.bit(); // repeat_first_field
            b.bit(); // chroma_420_type
            progressive_frame_ = b.bit();
            if (structure_ != 3)
                return fail(error_code::unsupported_feature, operation::mpeg2, at, 3, structure_);
            if (dc_precision_ == 3)
                return fail(error_code::unsupported_feature, operation::mpeg2, at); // not in Main Profile
        }
        case 3 => { // quant matrix extension
            if (b.bit())
                for (unsigned i = 0; i < 64; ++i)
                    intra_q_[tables::zigzag[i]] = u8(b.get(8));
            if (b.bit())
                for (unsigned i = 0; i < 64; ++i)
                    non_intra_q_[tables::zigzag[i]] = u8(b.get(8));
            for (unsigned i = 0; i < 64; ++i)
                if (!intra_q_[i] || !non_intra_q_[i])
                    return bad(at, error_code::invalid_header);
            // Chroma matrices are not used in 4:2:0.
        }
        case _ => {} // other extensions carry nothing the decoder needs
        };
        if (b.overrun(size_))
            return bad(at, error_code::unexpected_eof);
        return {};
    }

    // Replicates the picture edges into the border so out-of-picture vectors read edge pixels.
    [[=hoshino::hot]] void extend(int i) noexcept {
        auto edge = [](u8 *p, std::ptrdiff_t stride, unsigned w, unsigned h, int border) {
            for (unsigned y = 0; y < h; ++y) {
                u8 *row = p + y * stride;
                std::memset(row - border, row[0], border);
                std::memset(row + w, row[w - 1], border);
            }
            for (int y = 1; y <= border; ++y) {
                std::memcpy(p - y * stride - border, p - border, w + 2 * border);
                std::memcpy(p + (h - 1 + y) * stride - border, p + (h - 1) * stride - border, w + 2 * border);
            }
        };
        edge(frames_[i].y, ls_, width_, height_, pad);
        edge(frames_[i].u, cs_, width_ / 2, height_ / 2, cpad);
        edge(frames_[i].v, cs_, width_ / 2, height_ / 2, cpad);
    }

    [[=hoshino::hot]] unsigned quant_scale() const noexcept {
        return q_scale_type_ ? tables::nonlinear_scale[quant_code_] : quant_code_ * 2;
    }

    [[=hoshino::hot]] void reset_dc() noexcept {
        dc_pred_[0] = dc_pred_[1] = dc_pred_[2] = 128 << dc_precision_;
    }

    template <class Table> [[=hoshino::hot]] static tables::entry lookup(bits &b, const Table &t) noexcept {
        auto e = t.entries[b.peek(t.bits)];
        b.pos += e.length;
        return e;
    }

    template <class Table> [[=hoshino::hot]] static tables::entry lookup_dct(bits &b, const Table &t) noexcept {
        std::uint64_t w = b.peek64();
        unsigned z = unsigned(std::countl_zero(w));
        if (z >= t.rest.size())
            return {};
        unsigned r = t.rest[z];
        auto e = t.entries[t.offset[z] + unsigned((w << (z + 1)) >> (64 - r))];
        b.pos += e.length;
        // A (run, level) code is followed by its sign bit, already in the window: report it in
        // `sign` and consume it.
        if (e.a < tables::end_of_block && e.length) {
            e.sign = std::uint8_t(w >> (63 - e.length) & 1);
            b.pos += 1;
        }
        return e;
    }

    [[=hoshino::hot]] result<int> motion_component(bits &b, unsigned f_code, int prediction) noexcept {
        auto e = lookup(b, tables::motion);
        if (!e.length)
            return bad(b.pos / 8);
        int code = e.a;
        if (code && b.bit())
            code = -code;
        unsigned r_size = f_code - 1;
        int f = 1 << r_size, delta;
        if (f == 1 || code == 0)
            delta = code;
        else {
            int residual = int(b.get(r_size));
            delta = (std::abs(code) - 1) * f + residual + 1;
            if (code < 0)
                delta = -delta;
        }
        int v = prediction + delta, high = 16 * f - 1, low = -16 * f, range = 32 * f;
        if (v < low)
            v += range;
        else if (v > high)
            v -= range;
        return v;
    }

    [[=hoshino::hot]] result<void> motion_vectors(bits &b, unsigned s, macroblock_motion &m) noexcept {
        unsigned fx = f_code_[s][0], fy = f_code_[s][1];
        if (fx < 1 || fx > 9 || fy < 1 || fy > 9)
            return bad(b.pos / 8, error_code::invalid_header);
        match (m.motion_type) {
        case 1 => { // field prediction in a frame picture
            for (unsigned r = 0; r < 2; ++r) {
                m.field_select[r][s] = b.bit();
                int x = motion_component(b, fx, pmv_[r][s][0])??;
                int y = motion_component(b, fy, pmv_[r][s][1] >> 1)??;
                pmv_[r][s][0] = m.mv[r][s][0] = x;
                m.mv[r][s][1] = y;
                pmv_[r][s][1] = y * 2;
            }
        }
        case 2 => { // frame prediction
            int x = motion_component(b, fx, pmv_[0][s][0])??;
            int y = motion_component(b, fy, pmv_[0][s][1])??;
            pmv_[0][s][0] = pmv_[1][s][0] = m.mv[0][s][0] = x;
            pmv_[0][s][1] = pmv_[1][s][1] = m.mv[0][s][1] = y;
        }
        case _ => return fail(error_code::unsupported_feature, operation::mpeg2, b.pos / 8); // dual prime
        };
        return {};
    }

    // `count` macroblocks side by side share the vector; a run whose vector would need clamping at
    // the picture border is predicted one macroblock at a time so each is clamped as on its own.
    [[=hoshino::hot]] void block_prediction(const frame &dst, const frame &ref, int x, int y, int vx, int vy,
                                            unsigned field, unsigned select, bool by_field, bool average,
                                            int count = 1) noexcept {
        if (count > 1) {
            int first = x + (vx >> 1), last = x + 16 * (count - 1) + (vx >> 1);
            int cfirst = x / 2 + ((vx / 2) >> 1), clast = x / 2 + 8 * (count - 1) + ((vx / 2) >> 1);
            if (first < -(pad - 2) || last > int(width_) + pad - 18 || cfirst < -(cpad - 2) ||
                clast > int(width_ / 2) + cpad - 10) {
                for (int k = 0; k < count; ++k)
                    block_prediction(dst, ref, x + 16 * k, y, vx, vy, field, select, by_field, average);
                return;
            }
        }
        // Luma: frame blocks are 16x16; field blocks 16x8 on every other line.
        std::ptrdiff_t lstride = by_field ? 2 * ls_ : ls_, cstride = by_field ? 2 * cs_ : cs_;
        int rows = by_field ? 8 : 16, fy = by_field ? y / 2 : y;
        int sx = x + (vx >> 1), sy = fy + (vy >> 1);
        int lw = int(width_), lh = by_field ? int(height_ / 2) : int(height_);
        int lim = by_field ? pad / 2 - 2 : pad - 2;
        if (count == 1)
            sx = std::clamp(sx, -(pad - 2), lw + pad - 18);
        sy = std::clamp(sy, -lim, lh + lim - rows - 1);
        u8 *d = dst.y + (by_field ? field * ls_ : 0) + std::ptrdiff_t(fy) * lstride + x;
        const u8 *src = ref.y + (by_field ? select * ls_ : 0) + std::ptrdiff_t(sy) * lstride + sx;
        if (count == 1)
            kernels::predict(d, lstride, src, lstride, 16, rows, vx & 1, vy & 1, average);
        else
            kernels::predict_wide(d, lstride, src, lstride, 16 * count, rows, vx & 1, vy & 1, average);
        // Chroma: vectors halved toward zero, 8x8 or 8x4 blocks.
        int cvx = vx / 2, cvy = vy / 2, cx = x / 2, cy = fy / 2, crows = rows / 2;
        int csx = cx + (cvx >> 1), csy = cy + (cvy >> 1);
        int clim = by_field ? cpad / 2 - 2 : cpad - 2;
        if (count == 1)
            csx = std::clamp(csx, -(cpad - 2), lw / 2 + cpad - 10);
        csy = std::clamp(csy, -clim, lh / 2 + clim - crows - 1);
        for (int plane = 0; plane < 2; ++plane) {
            u8 *db = (plane ? dst.v : dst.u) + (by_field ? field * cs_ : 0) + std::ptrdiff_t(cy) * cstride + cx;
            const u8 *sb = (plane ? ref.v : ref.u) + (by_field ? select * cs_ : 0) + std::ptrdiff_t(csy) * cstride + csx;
            if (count == 1)
                kernels::predict(db, cstride, sb, cstride, 8, crows, cvx & 1, cvy & 1, average);
            else
                kernels::predict_wide(db, cstride, sb, cstride, 8 * count, crows, cvx & 1, cvy & 1, average);
        }
    }

    // Forms the motion-compensated prediction of a macroblock in the target frame.
    [[=hoshino::hot]] void predict(int target, unsigned address, const macroblock_motion &m, int count = 1) noexcept {
        unsigned mx = address % mb_width_, my = address / mb_width_;
        auto &dst = frames_[target];
        bool averaged = false;
        for (unsigned s = 0; s < 2; ++s) {
            if (!(m.flags & (s ? tables::backward : tables::forward)))
                continue;
            // Forward prediction reads the older reference in B pictures and the newer in P.
            int which = s ? newer_ : (type_ == picture_type::bidirectional ? older_ : newer_);
            if (which < 0) {
                missing_forward_ = true;
                continue;
            }
            const frame &ref = frames_[which];
            if (m.motion_type == 2)
                block_prediction(dst, ref, int(16 * mx), int(16 * my), m.mv[0][s][0], m.mv[0][s][1], 0, 0, false, averaged,
                                 count);
            else
                for (unsigned r = 0; r < 2; ++r)
                    block_prediction(dst, ref, int(16 * mx), int(16 * my), m.mv[r][s][0], m.mv[r][s][1], r,
                                     m.field_select[r][s], true, averaged, count);
            averaged = true;
        }
    }

    // Intra starts with a predicted DC. Inter can use a short first code.
    // Both use the same escape decoding, clipping and mismatch control.
    template<bool Intra>
    [[=hoshino::hot]] result<bool> coefficients(bits &b, unsigned i, unsigned qs) noexcept {
        std::memset(block_, 0, sizeof block_);
        if constexpr (Intra) {
            unsigned cc = i < 4 ? 0 : i - 3;
            auto s = cc ? lookup(b, tables::dc_chroma) : lookup(b, tables::dc_luma);
            if (!s.length)
                return bad(b.pos / 8);
            int diff = 0;
            if (s.a) {
                int v = int(b.get(s.a));
                diff = v >> (s.a - 1) ? v : v - ((1 << s.a) - 1);
            }
            dc_pred_[cc] += diff;
            if (dc_pred_[cc] < 0 || dc_pred_[cc] >= (256 << dc_precision_))
                return bad(b.pos / 8, error_code::out_of_bounds);
            int dc = dc_pred_[cc] << (3 - dc_precision_);
            block_[0] = std::int16_t(dc);
        }
        rows_ = Intra;
        int sum = block_[0], n = Intra ? 0 : -1;
        const auto &quant = Intra ? intra_q_ : non_intra_q_;
        const auto &scan = alternate_ ? tables::alternate : tables::zigzag;
        for (bool first = !Intra;; first = false) {
            int run, level;
            if (first && b.peek(1)) {
                // The first coefficient codes (0, 1) as "1s".
                b.pos += 1;
                run = 0;
                level = b.bit() ? -1 : 1;
            } else {
                auto e = Intra && intra_vlc_ ? lookup_dct(b, tables::dct_one) : lookup_dct(b, tables::dct_zero);
                if (!e.length || (first && e.a == tables::end_of_block))
                    return bad(b.pos / 8);
                if (e.a == tables::end_of_block)
                    break;
                if (e.a == tables::escape) {
                    run = int(b.get(6));
                    level = int(b.get(12));
                    if (!(level & 2047))
                        return bad(b.pos / 8);
                    if (level & 2048)
                        level -= 4096;
                } else {
                    run = e.a;
                    level = e.sign ? -int(e.b) : int(e.b);
                }
            }
            n += run + 1;
            if (n > 63)
                return bad(b.pos / 8, error_code::out_of_bounds);
            unsigned j = scan[unsigned(n)];
            int magnitude = Intra ? std::abs(level) : 2 * std::abs(level) + 1;
            int value = (magnitude * int(qs) * quant[j]) >> (Intra ? 4 : 5);
            value = std::min(value, level < 0 ? 2048 : 2047);
            value = level < 0 ? -value : value;
            block_[j] = std::int16_t(value);
            rows_ |= 1u << (j >> 3);
            sum += value;
            if (b.overrun(b.size))
                return bad(b.size, error_code::unexpected_eof);
        }
        if (!(sum & 1)) {
            block_[63] ^= 1;
            rows_ |= 0x80;
            return false;
        }
        // Both scan orders start at DC and every run advances n.
        return !Intra && n == 0;
    }

    [[=hoshino::hot]] result<void> macroblock(bits &b, int target, unsigned address) noexcept {
        const tables::entry e = match (type_) -> tables::entry {
            case picture_type::intra => lookup(b, tables::i_type);
            case picture_type::predicted => lookup(b, tables::p_type);
            case picture_type::bidirectional => lookup(b, tables::b_type);
        };
        if (!e.length)
            return bad(b.pos / 8);
        macroblock_motion m;
        m.flags = e.a;
        const bool intra = m.flags & tables::intra;
        m.motion_type = 2;
        if ((m.flags & (tables::forward | tables::backward)) && !frame_pred_) {
            m.motion_type = u8(b.get(2));
            if (!m.motion_type)
                return bad(b.pos / 8, error_code::invalid_record);
        }
        bool field_dct = false;
        if (!frame_pred_ && (intra || (m.flags & tables::pattern)))
            field_dct = b.bit();
        if (m.flags & tables::quant) {
            quant_code_ = b.get(5);
            if (!quant_code_)
                return bad(b.pos / 8);
        }
        if (intra) {
            if (concealment_) {
                macroblock_motion c;
                c.motion_type = 2;
                motion_vectors(b, 0, c)??;
                if (!b.bit()) // marker
                    return bad(b.pos / 8, error_code::invalid_record);
            } else
                std::memset(pmv_, 0, sizeof pmv_);
        } else {
            reset_dc();
            if (m.flags & tables::forward)
                motion_vectors(b, 0, m)??;
            if (m.flags & tables::backward)
                motion_vectors(b, 1, m)??;
            if (type_ == picture_type::predicted && !(m.flags & tables::forward)) {
                // "No MC" in a P picture predicts from the same place with zero vectors.
                std::memset(pmv_, 0, sizeof pmv_);
                m.flags |= tables::forward;
                m.motion_type = 2;
                m.mv[0][0][0] = m.mv[0][0][1] = 0;
            }
            if (type_ == picture_type::bidirectional && !(m.flags & (tables::forward | tables::backward)))
                return bad(b.pos / 8, error_code::invalid_record);
            predict(target, address, m);
        }
        unsigned pattern = intra ? 63 : 0;
        if (m.flags & tables::pattern) {
            auto p = lookup(b, tables::coded_pattern);
            if (!p.length || !p.a) // coded_block_pattern 0 is reserved for 4:2:2/4:4:4
                return bad(b.pos / 8);
            pattern = p.a;
        }
        unsigned mx = address % mb_width_, my = address / mb_width_;
        auto &f = frames_[target];
        const unsigned qs = quant_scale();
        for (unsigned i = 0; i < 6; ++i) {
            if (!(pattern & (32u >> i)))
                continue;
            u8 *dst;
            std::ptrdiff_t stride;
            if (i < 4) {
                unsigned x = 16 * mx + 8 * (i & 1);
                if (field_dct) {
                    dst = f.y + std::ptrdiff_t(16 * my + (i >> 1)) * ls_ + x;
                    stride = 2 * ls_;
                } else {
                    dst = f.y + std::ptrdiff_t(16 * my + 8 * (i >> 1)) * ls_ + x;
                    stride = ls_;
                }
            } else {
                dst = (i == 4 ? f.u : f.v) + std::ptrdiff_t(8 * my) * cs_ + 8 * mx;
                stride = cs_;
            }
            if (intra) {
                coefficients<true>(b, i, qs)??;
                kernels::idct_put(block_, dst, stride, rows_);
            } else {
                bool dc_only = coefficients<false>(b, i, qs)??;
                if (dc_only)
                    kernels::dc_add(block_[0], dst, stride);
                else
                    kernels::idct_add(block_, dst, stride, rows_);
            }
        }
        last_ = m;
        if (!cover(address))
            return bad(b.pos / 8, error_code::invalid_record);
        return {};
    }

    // Skipped macroblocks address..address+n-1, predicted a row segment at a time.
    [[=hoshino::hot]] result<void> skipped(int target, unsigned address, unsigned n) noexcept {
        if (address + n > mb_width_ * mb_height_)
            return bad(0, error_code::out_of_bounds);
        reset_dc();
        macroblock_motion m;
        if (type_ == picture_type::predicted) {
            std::memset(pmv_, 0, sizeof pmv_);
            m.flags = tables::forward;
            m.motion_type = 2;
        } else {
            // A skipped macroblock in a B frame picture keeps the previous macroblock's directions but
            // is always frame-predicted, from the motion vector predictors (7.6.6.4). After a
            // field-predicted macroblock the predictors hold the field vectors in frame units.
            if (last_.flags & tables::intra)
                return bad(0, error_code::invalid_record);
            m.flags = last_.flags & (tables::forward | tables::backward);
            m.motion_type = 2;
            for (unsigned s = 0; s < 2; ++s)
                for (unsigned t = 0; t < 2; ++t)
                    m.mv[0][s][t] = pmv_[0][s][t];
        }
        while (n) {
            unsigned in_row = std::min(n, mb_width_ - address % mb_width_);
            predict(target, address, m, int(in_row));
            for (unsigned k = 0; k < in_row; ++k)
                if (!cover(address + k))
                    return bad(0, error_code::invalid_record);
            address += in_row;
            n -= in_row;
        }
        return {};
    }

    [[=hoshino::hot]] result<void> slice(int target, unsigned row, std::size_t begin, std::size_t end) noexcept {
        if (row >= mb_height_)
            return bad(begin, error_code::out_of_bounds);
        auto b = reader(begin, end);
        quant_code_ = b.get(5);
        if (!quant_code_)
            return bad(begin);
        if (b.peek(1)) {
            b.get(1 + 1 + 7);
            while (b.bit())
                b.get(8);
        } else
            b.bit();
        reset_dc();
        std::memset(pmv_, 0, sizeof pmv_);
        last_ = {};
        int address = int(row * mb_width_) - 1;
        bool first = true;
        for (;;) {
            unsigned increment = 0;
            for (;;) {
                auto e = lookup(b, tables::address);
                if (!e.length)
                    return bad(b.pos / 8);
                if (e.a == tables::address_escape) {
                    increment += 33;
                    if (increment > mb_width_ * mb_height_)
                        return bad(b.pos / 8, error_code::out_of_bounds);
                    continue;
                }
                increment += e.a;
                break;
            }
            if (first) {
                address += int(increment);
                first = false;
            } else {
                if (increment > 1) {
                    if (type_ == picture_type::intra)
                        return bad(b.pos / 8, error_code::invalid_record);
                    skipped(target, unsigned(address) + 1, increment - 1)??;
                }
                address += int(increment);
            }
            if (address < 0 || unsigned(address) >= mb_width_ * mb_height_)
                return bad(b.pos / 8, error_code::out_of_bounds);
            macroblock(b, target, unsigned(address))??;
            if (b.overrun(end))
                return bad(end, error_code::unexpected_eof);
            // A slice ends where 23 zero bits begin the next start code.
            if (!b.peek(23))
                break;
        }
        return {};
    }

    // Decodes a whole picture; returns the frame index, or -1 for a skipped B picture.
    [[=hoshino::hot]] result<int> picture_header(std::size_t at) noexcept {
        if (!have_extension_)
            return fail(error_code::unsupported_feature, operation::mpeg2, at); // MPEG-1
        auto b = reader(at + 4);
        temporal_ = b.get(10);
        unsigned type = b.get(3);
        b.get(16); // vbv_delay
        if (type == 2 || type == 3) {
            b.get(4); // full_pel_forward_vector, forward_f_code (MPEG-2 uses the extension)
            if (type == 3)
                b.get(4);
        }
        if (type < 1 || type > 3)
            return bad(at, error_code::unsupported_feature);
        while (b.bit())
            b.get(8);
        type_ = picture_type(type);
        // The picture coding extension follows before the first slice.
        std::size_t next = kernels::find_start(stream_, size_, (b.pos + 7) / 8);
        if (next + 5 > size_ || stream_[next + 3] != 0xB5 || (stream_[next + 4] >> 4) != 8)
            return bad(next, error_code::invalid_header);
        extension(next)??;
        cursor_ = next + 4;
        if (type_ == picture_type::predicted && newer_ < 0)
            return bad(at, error_code::invalid_record); // no reference for a P picture
        // A B picture needs the newer reference; without the older one (the leading B pictures of a
        // closed GOP) it decodes as long as no macroblock asks for forward prediction.
        bool skip = type_ == picture_type::bidirectional && newer_ < 0;
        missing_forward_ = false;
        int target = 0;
        if (type_ != picture_type::bidirectional && older_ >= 0)
            target = older_;
        else
            while (target == older_ || target == newer_)
                ++target;
        // Extensions and user data may precede the first slice.
        for (;;) {
            std::size_t s = kernels::find_start(stream_, size_, cursor_);
            if (s + 4 > size_)
                return bad(s, error_code::unexpected_eof);
            u8 code = stream_[s + 3];
            if (code >= 0x01 && code <= 0xAF)
                break; // the first slice
            match (code) {
            case 0xB5 => extension(s)??;
            case 0xB2 => {} // user data
            case _ => return bad(s, error_code::invalid_record);
            };
            cursor_ = s + 4;
        }
        decoded_ = 0;
        covered_.fill(0);
        for (;;) {
            std::size_t s = kernels::find_start(stream_, size_, cursor_);
            if (s + 4 > size_)
                break;
            u8 code = stream_[s + 3];
            if (code < 0x01 || code > 0xAF)
                break;
            std::size_t end = kernels::find_start(stream_, size_, s + 4);
            if (!skip && !missing_forward_)
                slice(target, code - 1u, s + 4, end)??;
            cursor_ = end;
        }
        if (skip || missing_forward_)
            return -1;
        if (decoded_ != mb_width_ * mb_height_)
            return fail(error_code::invalid_record, operation::mpeg2, at, mb_width_ * mb_height_, decoded_);
        auto &f = frames_[target];
        f.temporal_reference = temporal_;
        f.type = type_;
        f.progressive = progressive_frame_;
        if (type_ != picture_type::bidirectional) {
            extend(target);
            older_ = newer_;
            newer_ = target;
        }
        return target;
    }

  public:
    // The next picture in display order, or nullptr after the last one.
    [[=hoshino::hot]] result<const picture *> next() noexcept {
        picture &out = shown_;
        for (;;) {
            if (ended_) {
                if (pending_ < 0)
                    return nullptr;
                out = view(pending_);
                pending_ = -1;
                return &out;
            }
            std::size_t at = kernels::find_start(stream_, size_, cursor_);
            if (at + 4 > size_) {
                ended_ = true;
                continue;
            }
            u8 code = stream_[at + 3];
            cursor_ = at + 4;
            match (code) {
            case 0xB3 => sequence_header(at)??;
            case 0xB5 => extension(at)??;
            case 0xB7 => { ended_ = true; }
            case 0x00 => {
                if (!sequence_)
                    return bad(at, error_code::invalid_header);
                int target = picture_header(at)??;
                if (target < 0)
                    continue; // a B picture without both references is skipped
                if (type_ == picture_type::bidirectional) {
                    out = view(target);
                    return &out;
                }
                // A reference picture displays the previous reference.
                int shown = pending_;
                pending_ = target;
                if (shown >= 0) {
                    out = view(shown);
                    return &out;
                }
            }
            case 0x01 ... 0xAF => return bad(at, error_code::invalid_record); // slice outside a picture
            // GOP headers, user data and other start codes carry nothing the decoder needs.
            case _ => {}
            };
        }
    }
};

struct pss {
    std::vector<std::byte> video, audio;
};
inline result<pss> demux(std::span<const std::byte> stream) {
    auto bad = [](std::size_t pos) { return fail(error_code::invalid_record, operation::mpeg2, pos); };
    auto b = reinterpret_cast<const u8 *>(stream.data());
    const std::size_t end = stream.size();
    pss out;
    std::size_t p = 0;
    while (end - p > 4) {
        if (end - p < 6 || b[p] || b[p + 1] || b[p + 2] != 1)
            return bad(p);
        const u8 type = b[p + 3];
        const std::size_t n = match (type) -> std::size_t {
            case 0xBA => end - p < 14 ? 0u : 14u + (b[p + 13] & 7); // pack header and stuffing
            case _ => 6u + b[p + 4] * 256u + b[p + 5];
        };
        if (!n || n > end - p)
            return bad(p);
        match (type) {
            case 0xBA or 0xBB or 0xBE or 0xBF => {} // pack, system, padding, private stream 2
            case 0xBD or 0xE0 => {
                if (n < 9) return bad(p);
                const bool sound = type == 0xBD;
                const std::size_t start = 9u + b[p + 8] + (sound ? 4u : 0u);
                if (start > n) return bad(p);
                auto &dst = sound ? out.audio : out.video;
                dst.insert(dst.end(), stream.begin() + p + start, stream.begin() + p + n);
            }
            case _ => { return bad(p); }
        };
        p += n;
    }
    if (end - p != 4 || b[p] || b[p + 1] || b[p + 2] != 1 || b[p + 3] != 0xB9 || out.video.empty())
        return bad(p);
    return out;
}

// The SShd/SSbd header of PSS sound: 16-bit little-endian PCM, channels interleaved in blocks
// of `interleave` bytes. Only PCM (type 1) is accepted.
struct sshd {
    unsigned rate, channels, interleave;
    std::span<const std::byte> body; // whole interleave blocks
};
inline result<sshd> parse_sshd(std::span<const std::byte> audio) {
    auto bad = [](std::size_t pos) { return fail(error_code::invalid_header, operation::mpeg2, pos); };
    auto le = [&](std::size_t at) { return hoshino::load_le<unsigned>(audio, at); };
    if (audio.size() <= 40 || std::memcmp(audio.data(), "SShd", 4) || le(4) != 24)
        return bad(0);
    if (le(8) != 1)
        return fail(error_code::unsupported_feature, operation::mpeg2, 8, 1, le(8));
    sshd h{le(12), le(16), le(20), audio.subspan(40)};
    if (!h.rate || !h.channels || h.channels > 8 || !h.interleave || h.interleave % 2 || std::memcmp(audio.data() + 32, "SSbd", 4) ||
        le(36) != h.body.size() || h.body.size() % (std::size_t(h.interleave) * h.channels))
        return bad(12);
    return h;
}
// Appends the body as interleaved frames: one sample per channel in channel order.
inline void interleave_pcm(const sshd &h, std::vector<std::int16_t> &out) {
    const std::size_t block = std::size_t(h.interleave) * h.channels;
    out.reserve(out.size() + h.body.size() / 2);
    for (std::size_t at = 0; at < h.body.size(); at += block)
        for (unsigned j = 0; j < h.interleave; j += 2)
            for (unsigned c = 0; c < h.channels; ++c)
                out.push_back(hoshino::load_le<std::int16_t>(h.body, at + std::size_t(c) * h.interleave + j));
}
}

friend module norma.test;
friend module norma.bench;
