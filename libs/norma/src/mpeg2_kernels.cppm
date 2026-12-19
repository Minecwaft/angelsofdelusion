module;
#include <immintrin.h>
export module norma.mpeg2:kernels;
import std;
import hoshino;

// MPEG-2 pixel kernels. Each AVX-512 kernel has a scalar reference with identical results;
// tests compare the two bit for bit, and the decoder uses only the AVX-512 forms.
namespace norma::mpeg2::kernels {
export {
using u8 = std::uint8_t;
using i16 = std::int16_t;

// Simple IDCT uses 14-bit cosine weights. Preserve the rounding at each pass.
inline constexpr int W1 = 22725, W2 = 21407, W3 = 19266, W4 = 16383, W5 = 12873, W6 = 8867, W7 = 4520;
inline constexpr int row_shift = 11, col_shift = 20;
// M[k][c]: weight of input c in output k for one 8-point pass.
inline constexpr int idct_matrix[8][8] = {
    {W4, W1, W2, W3, W4, W5, W6, W7},     {W4, W3, W6, -W7, -W4, -W1, -W2, -W5},
    {W4, W5, -W6, -W1, -W4, W7, W2, W3},  {W4, W7, -W2, -W5, W4, W3, -W6, -W1},
    {W4, -W7, -W2, W5, W4, -W3, -W6, W1}, {W4, -W5, -W6, W1, -W4, -W7, W2, -W3},
    {W4, -W3, W6, W7, -W4, W1, -W2, W5},  {W4, -W1, W2, -W3, W4, -W5, W6, -W7}};

} // export

namespace detail {
// The scalar references accumulate modulo 2^32, as vpmaddwd and vpaddd do, so even extreme
// int16 inputs give the same (wrapped) result without signed overflow.
inline int wrap_dot(int bias, const int (&m)[8], const i16 *x, std::ptrdiff_t step) noexcept {
    std::uint32_t s = std::uint32_t(bias);
    for (int c = 0; c < 8; ++c)
        s += std::uint32_t(m[c]) * std::uint32_t(std::int32_t(x[c * step]));
    return std::bit_cast<std::int32_t>(s);
}
inline void ref_rows(const i16 *in, i16 *t) noexcept {
    for (int r = 0; r < 8; ++r) {
        const i16 *x = in + 8 * r;
        bool ac = false;
        for (int c = 1; c < 8; ++c)
            ac |= x[c] != 0;
        for (int k = 0; k < 8; ++k)
            t[8 * r + k] = ac ? i16(std::uint16_t(std::uint32_t(wrap_dot(1 << (row_shift - 1), idct_matrix[k], x, 1) >> row_shift)))
                              : i16(std::uint16_t(std::uint32_t(x[0]) * 8));
    }
}
inline int ref_column(const i16 *t, int y, int x) noexcept {
    return wrap_dot(W4 * ((1 << (col_shift - 1)) / W4), idct_matrix[y], t + x, 8) >> col_shift;
}
}

inline void ref_idct_put(const i16 *block, u8 *dst, std::ptrdiff_t stride) noexcept {
    alignas(64) i16 t[64];
    detail::ref_rows(block, t);
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x)
            dst[y * stride + x] = u8(std::clamp(detail::ref_column(t, y, x), 0, 255));
}
inline void ref_idct_add(const i16 *block, u8 *dst, std::ptrdiff_t stride) noexcept {
    alignas(64) i16 t[64];
    detail::ref_rows(block, t);
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x)
            dst[y * stride + x] = u8(std::clamp(dst[y * stride + x] + detail::ref_column(t, y, x), 0, 255));
}

export {
namespace detail {
struct alignas(64) weights {
    std::array<int, 16> lane;
};
// Pair weights for vpmaddwd: lane holds M[k][2j] | M[k][2j+1] << 16 for the lane's output k.
consteval weights pairs_for(int k0, int k1, int j) {
    weights w{};
    for (int lane = 0; lane < 16; ++lane) {
        int k = lane < 8 ? (k0 < 0 ? lane : k0) : (k1 < 0 ? lane - 8 : k1);
        w.lane[lane] = int(std::uint32_t(std::uint16_t(idct_matrix[k][2 * j])) |
                           std::uint32_t(std::uint16_t(idct_matrix[k][2 * j + 1])) << 16);
    }
    return w;
}
// Row pass: lanes 0-7 are outputs k = 0..7 of one row, lanes 8-15 of the next.
inline constexpr weights row_w[4]{pairs_for(-1, -1, 0), pairs_for(-1, -1, 1), pairs_for(-1, -1, 2), pairs_for(-1, -1, 3)};
// Column pass for output rows (2i, 2i+1).
inline constexpr weights col_w[4][4]{
    {pairs_for(0, 1, 0), pairs_for(0, 1, 1), pairs_for(0, 1, 2), pairs_for(0, 1, 3)},
    {pairs_for(2, 3, 0), pairs_for(2, 3, 1), pairs_for(2, 3, 2), pairs_for(2, 3, 3)},
    {pairs_for(4, 5, 0), pairs_for(4, 5, 1), pairs_for(4, 5, 2), pairs_for(4, 5, 3)},
    {pairs_for(6, 7, 0), pairs_for(6, 7, 1), pairs_for(6, 7, 2), pairs_for(6, 7, 3)}};
inline __m512i load_w(const weights &w) noexcept { return _mm512_load_si512(w.lane.data()); }

// Pack adjacent rows as column pairs for the second pass.
[[=hoshino::hot]] inline __m512i row_pair(const i16 *in, int j) noexcept {
    const __m256i words = _mm256_loadu_si256((const __m256i *)(in + 16 * j));
    const __m512i x = _mm512_permutexvar_epi64(_mm512_setr_epi64(0, 1, 0, 1, 2, 3, 2, 3), _mm512_castsi256_si512(words));
    __m512i s = _mm512_add_epi32(_mm512_set1_epi32(1 << (row_shift - 1)),
                                 _mm512_madd_epi16(_mm512_shuffle_epi32(x, _MM_PERM_AAAA), load_w(row_w[0])));
    s = _mm512_add_epi32(s, _mm512_madd_epi16(_mm512_shuffle_epi32(x, _MM_PERM_BBBB), load_w(row_w[1])));
    s = _mm512_add_epi32(s, _mm512_madd_epi16(_mm512_shuffle_epi32(x, _MM_PERM_CCCC), load_w(row_w[2])));
    s = _mm512_add_epi32(s, _mm512_madd_epi16(_mm512_shuffle_epi32(x, _MM_PERM_DDDD), load_w(row_w[3])));
    s = _mm512_srai_epi32(s, row_shift);
    // A row with zero AC terms keeps DC * 8 (wrapped to 16 bits).
    const __mmask16 nz = _mm256_test_epi16_mask(words, words);
    const __mmask16 dc_only = __mmask16(((nz & 0xFE) ? 0 : 0x00FF) | ((nz & 0xFE00) ? 0 : 0xFF00));
    const __m512i dc = _mm512_permutexvar_epi32(_mm512_setr_epi32(0, 0, 0, 0, 0, 0, 0, 0, 8, 8, 8, 8, 8, 8, 8, 8),
                                                _mm512_slli_epi32(_mm512_cvtepi16_epi32(words), 3));
    s = _mm512_mask_mov_epi32(s, dc_only, dc);
    const __m256i t = _mm512_cvtepi32_epi16(s);
    const __m128i a = _mm256_castsi256_si128(t), b = _mm256_extracti128_si256(t, 1);
    return _mm512_broadcast_i64x4(_mm256_set_m128i(_mm_unpackhi_epi16(a, b), _mm_unpacklo_epi16(a, b)));
}
// Branch-free: a zero pair adds nothing, which is cheaper than a mispredicted test.
template <int I> [[=hoshino::hot]] inline __m512i column(const __m512i (&pairs)[4]) noexcept {
    __m512i s = _mm512_set1_epi32(W4 * ((1 << (col_shift - 1)) / W4));
    s = _mm512_add_epi32(s, _mm512_madd_epi16(pairs[0], load_w(col_w[I][0])));
    s = _mm512_add_epi32(s, _mm512_madd_epi16(pairs[1], load_w(col_w[I][1])));
    s = _mm512_add_epi32(s, _mm512_madd_epi16(pairs[2], load_w(col_w[I][2])));
    s = _mm512_add_epi32(s, _mm512_madd_epi16(pairs[3], load_w(col_w[I][3])));
    return _mm512_srai_epi32(s, col_shift);
}
// Two 8-pixel rows from 16 dwords: negatives clamp to 0, vpmovusdb saturates above 255.
[[=hoshino::hot]] inline void store_rows(u8 *dst, std::ptrdiff_t stride, __m512i v) noexcept {
    const __m128i b = _mm512_cvtusepi32_epi8(_mm512_max_epi32(v, _mm512_setzero_si512()));
    _mm_storel_epi64((__m128i *)dst, b);
    _mm_storel_epi64((__m128i *)(dst + stride), _mm_unpackhi_epi64(b, b));
}
[[=hoshino::hot]] inline __m512i load_rows(const u8 *dst, std::ptrdiff_t stride) noexcept {
    return _mm512_cvtepu8_epi32(
        _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i *)dst), _mm_loadl_epi64((const __m128i *)(dst + stride))));
}
// `rows` has bit r set when row r of the block may be nonzero; the row pass skips zero row
// pairs, which matters because typical blocks hold two or three coefficients.
template <bool Add> [[=hoshino::hot]] inline void idct(const i16 *block, unsigned rows, u8 *dst, std::ptrdiff_t stride) noexcept {
    __m512i pairs[4];
    for (int j = 0; j < 4; ++j)
        pairs[j] = rows >> (2 * j) & 3 ? row_pair(block, j) : _mm512_setzero_si512();
    auto out = [&](__m512i v, int y) {
        u8 *d = dst + y * stride;
        if constexpr (Add)
            v = _mm512_add_epi32(v, load_rows(d, stride));
        store_rows(d, stride, v);
    };
    out(column<0>(pairs), 0);
    out(column<1>(pairs), 2);
    out(column<2>(pairs), 4);
    out(column<3>(pairs), 6);
}
}

// The decoder's IDCT on a raster-order block. `rows` marks rows that may hold nonzero
// coefficients; a row outside it must be zero.
[[=hoshino::hot]] inline void idct_put(const i16 *block, u8 *dst, std::ptrdiff_t stride, unsigned rows = 0xFF) noexcept {
    detail::idct<false>(block, rows, dst, stride);
}
[[=hoshino::hot]] inline void idct_add(const i16 *block, u8 *dst, std::ptrdiff_t stride, unsigned rows = 0xFF) noexcept {
    detail::idct<true>(block, rows, dst, stride);
}
// A block whose only nonzero coefficient is F[0][0] adds the same value to every pixel.
[[=hoshino::hot]] inline int dc_value(i16 dc) noexcept {
    return (W4 * (i16(std::uint16_t(std::uint32_t(dc) * 8)) + (1 << (col_shift - 1)) / W4)) >> col_shift;
}
[[=hoshino::hot]] inline void dc_add(i16 dc, u8 *dst, std::ptrdiff_t stride) noexcept {
    const __m128i d = _mm_set1_epi16(short(std::clamp(dc_value(dc), -255, 255)));
    for (int y = 0; y < 8; y += 2) {
        const __m128i p = _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i *)(dst + y * stride)),
                                             _mm_loadl_epi64((const __m128i *)(dst + (y + 1) * stride)));
        const __m128i r = _mm_packus_epi16(_mm_add_epi16(_mm_cvtepu8_epi16(p), d),
                                           _mm_add_epi16(_mm_cvtepu8_epi16(_mm_srli_si128(p, 8)), d));
        _mm_storel_epi64((__m128i *)(dst + y * stride), r);
        _mm_storel_epi64((__m128i *)(dst + (y + 1) * stride), _mm_unpackhi_epi64(r, r));
    }
}

} // export

inline void ref_predict(u8 *dst, std::ptrdiff_t ds, const u8 *src, std::ptrdiff_t ss, int w, int h, int hx, int hy,
                        bool average) noexcept {
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const u8 *p = src + y * ss + x;
            int v;
            if (hx && hy)
                v = (p[0] + p[1] + p[ss] + p[ss + 1] + 2) >> 2;
            else if (hx)
                v = (p[0] + p[1] + 1) >> 1;
            else if (hy)
                v = (p[0] + p[ss] + 1) >> 1;
            else
                v = p[0];
            u8 &d = dst[y * ds + x];
            d = average ? u8((d + v + 1) >> 1) : u8(v);
        }
}
export {
namespace detail {
// One 16-pixel row per xmm. Mode: 0 full-pel, 1 horizontal, 2 vertical, 3 both half-pel.
template <int Mode, bool Average>
[[=hoshino::hot]] inline void predict16(u8 *dst, std::ptrdiff_t ds, const u8 *src, std::ptrdiff_t ss, int h) noexcept {
    auto ld = [](const u8 *p) { return _mm_loadu_si128((const __m128i *)p); };
    auto put = [&](u8 *d, __m128i v) {
        if constexpr (Average)
            v = _mm_avg_epu8(v, ld(d));
        _mm_storeu_si128((__m128i *)d, v);
    };
    if constexpr (Mode == 3) {
        // Sliding sums of horizontally adjacent pixels: each source row is loaded and summed once.
        const __m256i two = _mm256_set1_epi16(2);
        auto row_sum = [&](const u8 *p) {
            return _mm256_add_epi16(_mm256_cvtepu8_epi16(ld(p)), _mm256_cvtepu8_epi16(ld(p + 1)));
        };
        __m256i prev = row_sum(src);
        for (int y = 0; y < h; ++y) {
            const __m256i cur = row_sum(src + (y + 1) * ss);
            put(dst + y * ds, _mm256_cvtepi16_epi8(_mm256_srli_epi16(_mm256_add_epi16(_mm256_add_epi16(prev, cur), two), 2)));
            prev = cur;
        }
    } else {
        for (int y = 0; y < h; ++y) {
            const u8 *p = src + y * ss;
            __m128i v;
            if constexpr (Mode == 0)
                v = ld(p);
            else if constexpr (Mode == 1)
                v = _mm_avg_epu8(ld(p), ld(p + 1));
            else
                v = _mm_avg_epu8(ld(p), ld(p + ss));
            put(dst + y * ds, v);
        }
    }
}
// Two 8-pixel rows per xmm.
template <int Mode, bool Average>
[[=hoshino::hot]] inline void predict8(u8 *dst, std::ptrdiff_t ds, const u8 *src, std::ptrdiff_t ss, int h) noexcept {
    auto ld = [](const u8 *p) { return _mm_loadl_epi64((const __m128i *)p); };
    auto two = [&](const u8 *p, std::ptrdiff_t s) { return _mm_unpacklo_epi64(ld(p), ld(p + s)); };
    [[maybe_unused]] __m128i carry = _mm_setzero_si128(); // Mode 3: pair sum of the next row
    for (int y = 0; y < h; y += 2) {
        const u8 *p = src + y * ss;
        __m128i v;
        if constexpr (Mode == 0)
            v = two(p, ss);
        else if constexpr (Mode == 1)
            v = _mm_avg_epu8(two(p, ss), two(p + 1, ss));
        else if constexpr (Mode == 2)
            v = _mm_avg_epu8(two(p, ss), two(p + ss, ss));
        else {
            // Rows y and y+1 from horizontal pair sums of rows y, y+1 and y+2 (each summed once).
            const __m128i k2 = _mm_set1_epi16(2);
            auto row_sum = [&](const u8 *q) { return _mm_add_epi16(_mm_cvtepu8_epi16(ld(q)), _mm_cvtepu8_epi16(ld(q + 1))); };
            const __m128i a = y ? carry : row_sum(p), b = row_sum(p + ss), c = row_sum(p + 2 * ss);
            carry = c;
            const __m128i r0 = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(a, b), k2), 2);
            const __m128i r1 = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(b, c), k2), 2);
            v = _mm_packus_epi16(r0, r1);
        }
        u8 *d = dst + y * ds;
        if constexpr (Average)
            v = _mm_avg_epu8(v, two(d, ds));
        _mm_storel_epi64((__m128i *)d, v);
        _mm_storel_epi64((__m128i *)(d + ds), _mm_unpackhi_epi64(v, v));
    }
}
// Any width that is a multiple of 8: 64 pixels per register with masked edges (32 in 16-bit lanes for the four-sample average).
template <int Mode, bool Average>
[[=hoshino::hot]] inline void predict_rows(u8 *dst, std::ptrdiff_t ds, const u8 *src, std::ptrdiff_t ss, int w, int h) noexcept {
    if constexpr (Mode == 3) {
        const __m512i two = _mm512_set1_epi16(2);
        for (int x = 0; x < w; x += 32) {
            const __mmask32 m = w - x >= 32 ? ~__mmask32{} : (__mmask32(1) << (w - x)) - 1;
            auto row_sum = [&](const u8 *p) {
                return _mm512_add_epi16(_mm512_cvtepu8_epi16(_mm256_maskz_loadu_epi8(m, p)),
                                        _mm512_cvtepu8_epi16(_mm256_maskz_loadu_epi8(m, p + 1)));
            };
            __m512i prev = row_sum(src + x);
            for (int y = 0; y < h; ++y) {
                const __m512i cur = row_sum(src + (y + 1) * ss + x);
                __m256i v = _mm512_cvtepi16_epi8(_mm512_srli_epi16(_mm512_add_epi16(_mm512_add_epi16(prev, cur), two), 2));
                u8 *d = dst + y * ds + x;
                if constexpr (Average)
                    v = _mm256_avg_epu8(v, _mm256_maskz_loadu_epi8(m, d));
                _mm256_mask_storeu_epi8(d, m, v);
                prev = cur;
            }
        }
    } else {
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; x += 64) {
                const __mmask64 m = w - x >= 64 ? ~__mmask64{} : (__mmask64(1) << (w - x)) - 1;
                const u8 *p = src + y * ss + x;
                __m512i v = _mm512_maskz_loadu_epi8(m, p);
                if constexpr (Mode == 1)
                    v = _mm512_avg_epu8(v, _mm512_maskz_loadu_epi8(m, p + 1));
                else if constexpr (Mode == 2)
                    v = _mm512_avg_epu8(v, _mm512_maskz_loadu_epi8(m, p + ss));
                u8 *d = dst + y * ds + x;
                if constexpr (Average)
                    v = _mm512_avg_epu8(v, _mm512_maskz_loadu_epi8(m, d));
                _mm512_mask_storeu_epi8(d, m, v);
            }
    }
}
template <template <int, bool> class Kernel, bool Average, class... Args>
[[=hoshino::hot]] inline void by_mode(int mode, Args... args) noexcept {
    switch (mode) {
    case 0: return Kernel<0, Average>::run(args...);
    case 1: return Kernel<1, Average>::run(args...);
    case 2: return Kernel<2, Average>::run(args...);
    default: return Kernel<3, Average>::run(args...);
    }
}
template <int M, bool A> struct block16 {
    static void run(u8 *d, std::ptrdiff_t ds, const u8 *s, std::ptrdiff_t ss, int h) noexcept { predict16<M, A>(d, ds, s, ss, h); }
};
template <int M, bool A> struct block8 {
    static void run(u8 *d, std::ptrdiff_t ds, const u8 *s, std::ptrdiff_t ss, int h) noexcept { predict8<M, A>(d, ds, s, ss, h); }
};
template <int M, bool A> struct region {
    static void run(u8 *d, std::ptrdiff_t ds, const u8 *s, std::ptrdiff_t ss, int w, int h) noexcept {
        predict_rows<M, A>(d, ds, s, ss, w, h);
    }
};
}
// One macroblock's luma (w = 16) or chroma (w = 8) block; h is even.
[[=hoshino::hot]] inline void predict(u8 *dst, std::ptrdiff_t ds, const u8 *src, std::ptrdiff_t ss, int w, int h, int hx,
                                      int hy, bool average) noexcept
    pre<audit>((w == 16 || w == 8) && h > 0 && h % 2 == 0) {
    const int mode = (hx & 1) | (hy & 1) << 1;
    if (w == 16)
        average ? detail::by_mode<detail::block16, true>(mode, dst, ds, src, ss, h)
                : detail::by_mode<detail::block16, false>(mode, dst, ds, src, ss, h);
    else
        average ? detail::by_mode<detail::block8, true>(mode, dst, ds, src, ss, h)
                : detail::by_mode<detail::block8, false>(mode, dst, ds, src, ss, h);
}
// A region any multiple of 8 pixels wide sharing one vector, such as a run of skipped macroblocks.
[[=hoshino::hot]] inline void predict_wide(u8 *dst, std::ptrdiff_t ds, const u8 *src, std::ptrdiff_t ss, int w, int h,
                                           int hx, int hy, bool average) noexcept
    pre<audit>(w > 0 && w % 8 == 0 && h > 0) {
    const int mode = (hx & 1) | (hy & 1) << 1;
    average ? detail::by_mode<detail::region, true>(mode, dst, ds, src, ss, w, h)
            : detail::by_mode<detail::region, false>(mode, dst, ds, src, ss, w, h);
}

// BT.601 limited range, rounded in 16.16 fixed point.
struct planes {
    const u8 *y, *u, *v;
    std::ptrdiff_t y_stride, c_stride;
    unsigned width, height;
    bool interlaced;
};
inline constexpr int cy = 76309, crv = 104597, cgu = 25675, cgv = 53279, cbu = 132201;
inline constexpr unsigned chroma_row(unsigned y, bool interlaced) noexcept {
    return interlaced ? ((y >> 2) << 1) | (y & 1) : y >> 1;
}
} // export

inline void ref_to_rgba(const planes &p, u8 *out) noexcept {
    for (unsigned y = 0; y < p.height; ++y) {
        const unsigned cr = chroma_row(y, p.interlaced);
        for (unsigned x = 0; x < p.width; ++x) {
            const int Y = (p.y[y * p.y_stride + x] - 16) * cy;
            const int U = p.u[cr * p.c_stride + x / 2] - 128, V = p.v[cr * p.c_stride + x / 2] - 128;
            u8 *o = out + (std::size_t(y) * p.width + x) * 4;
            o[0] = u8(std::clamp((Y + crv * V + 32768) >> 16, 0, 255));
            o[1] = u8(std::clamp((Y - cgu * U - cgv * V + 32768) >> 16, 0, 255));
            o[2] = u8(std::clamp((Y + cbu * U + 32768) >> 16, 0, 255));
            o[3] = 255;
        }
    }
}
export {
namespace detail {
// Two luma rows that share one chroma row: the chroma terms are computed once for both.
[[=hoshino::hot]] inline void rgba_rows(const u8 *y0, const u8 *y1, const u8 *u, const u8 *v, u8 *o0, u8 *o1,
                                        unsigned width) noexcept {
    const __m512i dup = _mm512_setr_epi32(0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7);
    const __m512i k16 = _mm512_set1_epi32(16), k128 = _mm512_set1_epi32(128), round = _mm512_set1_epi32(32768);
    const __m512i ky = _mm512_set1_epi32(cy), krv = _mm512_set1_epi32(crv), kgu = _mm512_set1_epi32(cgu),
                  kgv = _mm512_set1_epi32(cgv), kbu = _mm512_set1_epi32(cbu);
    const __m512i zero = _mm512_setzero_si512(), alpha = _mm512_set1_epi32(int(0xFF000000u));
    for (unsigned x = 0; x < width; x += 16) {
        const __m512i U = _mm512_sub_epi32(
            _mm512_permutexvar_epi32(dup, _mm512_cvtepu8_epi32(_mm_loadl_epi64((const __m128i *)(u + x / 2)))), k128);
        const __m512i V = _mm512_sub_epi32(
            _mm512_permutexvar_epi32(dup, _mm512_cvtepu8_epi32(_mm_loadl_epi64((const __m128i *)(v + x / 2)))), k128);
        // Rounding folded into the chroma terms; the sums equal the reference's exactly.
        const __m512i rc = _mm512_add_epi32(_mm512_mullo_epi32(V, krv), round);
        const __m512i gc = _mm512_sub_epi32(round, _mm512_add_epi32(_mm512_mullo_epi32(U, kgu), _mm512_mullo_epi32(V, kgv)));
        const __m512i bc = _mm512_add_epi32(_mm512_mullo_epi32(U, kbu), round);
        const __m512i k255 = _mm512_set1_epi32(255);
        auto channel = [&](__m512i Y, __m512i c) {
            return _mm512_min_epi32(_mm512_max_epi32(_mm512_srai_epi32(_mm512_add_epi32(Y, c), 16), zero), k255);
        };
        auto pixels = [&](const u8 *yr, u8 *o) {
            const __m512i Y = _mm512_mullo_epi32(_mm512_sub_epi32(_mm512_cvtepu8_epi32(_mm_loadu_si128((const __m128i *)(yr + x))), k16), ky);
            const __m512i r = channel(Y, rc), g = _mm512_slli_epi32(channel(Y, gc), 8), b = _mm512_slli_epi32(channel(Y, bc), 16);
            // r | g | b | alpha in two three-input ORs.
            _mm512_storeu_si512(o + x * 4, _mm512_ternarylogic_epi32(_mm512_ternarylogic_epi32(r, g, b, 0xFE), alpha, alpha, 0xFE));
        };
        pixels(y0, o0);
        pixels(y1, o1);
    }
}
}
[[=hoshino::hot]] inline void to_rgba(const planes &p, u8 *out) noexcept
    pre<audit>(p.width % 16 == 0 && p.height % 4 == 0) {
    const std::size_t row = std::size_t(p.width) * 4;
    auto pair = [&](unsigned a, unsigned b) {
        const std::ptrdiff_t c = std::ptrdiff_t(chroma_row(a, p.interlaced)) * p.c_stride;
        detail::rgba_rows(p.y + a * p.y_stride, p.y + b * p.y_stride, p.u + c, p.v + c, out + a * row, out + b * row, p.width);
    };
    for (unsigned y = 0; y < p.height; y += 4)
        if (p.interlaced) {
            pair(y, y + 2);     // top field rows share chroma row y / 2
            pair(y + 1, y + 3); // bottom field rows share chroma row y / 2 + 1
        } else {
            pair(y, y + 1);
            pair(y + 2, y + 3);
        }
}

} // export

// Byte position of the next 00 00 01 prefix at or after `from`, or `size` when there is none.
inline std::size_t ref_find_start(const u8 *data, std::size_t size, std::size_t from) noexcept {
    for (std::size_t i = from; i + 3 <= size; ++i)
        if (!data[i] && !data[i + 1] && data[i + 2] == 1)
            return i;
    return size;
}
export {
// One load per 64 bytes: a start code ends at a 01 byte whose two predecessors are zero; the zero
// mask of the previous block supplies predecessors that cross the block edge.
[[=hoshino::hot]] inline std::size_t find_start(const u8 *data, std::size_t size, std::size_t from) noexcept {
    std::size_t i = from;
    std::uint64_t carry = 0; // zero mask of the previous block (none before `from`)
    for (; i + 64 <= size; i += 64) {
        const __m512i v = _mm512_loadu_si512(data + i);
        const std::uint64_t z = _mm512_cmpeq_epi8_mask(v, _mm512_setzero_si512());
        const std::uint64_t one = _mm512_cmpeq_epi8_mask(v, _mm512_set1_epi8(1));
        const std::uint64_t hits = one & (z << 1 | carry >> 63) & (z << 2 | carry >> 62);
        if (hits)
            return i + std::size_t(std::countr_zero(hits)) - 2;
        carry = z;
    }
    return ref_find_start(data, size, i >= from + 2 ? i - 2 : from);
}
} // export
}
