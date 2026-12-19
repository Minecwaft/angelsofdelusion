module;
#include <immintrin.h>
export module ibuki:affine16;
import std;
import hoshino;

export namespace ibuki::affine {
struct columns {
    const float *field[10];
};
struct attributes {
    const unsigned *material, *color, *flags;
};
[[=hoshino::hot]] inline void expand16(columns a, columns b, attributes meta, float alpha, std::byte *const *dst,
                                        unsigned count) noexcept {
    if (!count || count > 16)
        return;
    using F=std::simd::vec<float,16>;
    using U=std::simd::vec<unsigned,16>;
    auto load = [&](const float *p) { return std::bit_cast<__m512>(std::simd::partial_load<F>(p,count)); };
    auto words = [&](const unsigned *p) { return std::bit_cast<__m512i>(std::simd::partial_load<U>(p,count)); };
    const auto zero = _mm512_setzero_ps(), one = _mm512_set1_ps(1.f);
    auto flags = words(meta.flags);
    auto snap = _mm512_test_epi32_mask(flags, _mm512_set1_epi32(1));
    auto t = _mm512_mask_mov_ps(_mm512_set1_ps(alpha >= 0 ? std::min(alpha, 1.f) : 0.f), snap, one);
    auto start = _mm512_cmp_ps_mask(t, zero, _CMP_EQ_OQ), end = _mm512_cmp_ps_mask(t, one, _CMP_EQ_OQ);
    auto mix = [&](__m512 x, __m512 y) {
        auto delta = y - x;
        auto mid = _mm512_fmadd_ps(delta, t, x);
        // Avoid an overflowing subtraction when finite endpoints have opposite signs.
        auto large =
            _mm512_cmp_ps_mask(_mm512_abs_ps(delta), _mm512_set1_ps(std::numeric_limits<float>::max()), _CMP_GT_OQ);
        mid = _mm512_mask_mov_ps(mid, large, x * (one - t) + y * t);
        return _mm512_mask_mov_ps(_mm512_mask_mov_ps(mid, start, x), end, y);
    };
    auto field = [&](unsigned j) { return mix(load(a.field[j]), load(b.field[j])); };
    auto x = load(a.field[3]), y = load(a.field[4]), z = load(a.field[5]), w = load(a.field[6]);
    auto bx = load(b.field[3]), by = load(b.field[4]), bz = load(b.field[5]), bw = load(b.field[6]);
    auto flip = _mm512_cmp_ps_mask(x * bx + y * by + z * bz + w * bw, zero, _CMP_LT_OQ);
    auto orient = [&](__m512 u, __m512 v) { return mix(u, _mm512_mask_sub_ps(v, flip, zero, v)); };
    x = orient(x, bx);
    y = orient(y, by);
    z = orient(z, bz);
    w = orient(w, bw);
    auto n = x * x + y * y + z * z + w * w;
    auto valid = __mmask16(_mm512_cmp_ps_mask(n, _mm512_set1_ps(1e-20f), _CMP_GT_OQ) &
                           _mm512_cmp_ps_mask(n, _mm512_set1_ps(std::numeric_limits<float>::max()), _CMP_LE_OQ));
    n = _mm512_mask_mov_ps(one, valid, n);
    auto k = _mm512_rsqrt14_ps(n);
    k = k * (_mm512_set1_ps(1.5f) - _mm512_set1_ps(.5f) * n * k * k);
    x = _mm512_maskz_mul_ps(valid, x, k);
    y = _mm512_maskz_mul_ps(valid, y, k);
    z = _mm512_maskz_mul_ps(valid, z, k);
    w = _mm512_mask_mul_ps(one, valid, w, k);
    auto sx = field(7), sy = field(8), sz = field(9), two = _mm512_set1_ps(2.f);
    // First transpose within 128-bit lanes, then assemble complete rows across lanes.
    struct group {
        __m512 row[4];
    };
    auto transpose = [](__m512 a, __m512 b, __m512 c, __m512 d) {
        auto ab = _mm512_unpacklo_ps(a, b), cd = _mm512_unpacklo_ps(c, d);
        auto ef = _mm512_unpackhi_ps(a, b), gh = _mm512_unpackhi_ps(c, d);
        return group{{_mm512_shuffle_ps(ab, cd, 0x44), _mm512_shuffle_ps(ab, cd, 0xee),
                      _mm512_shuffle_ps(ef, gh, 0x44), _mm512_shuffle_ps(ef, gh, 0xee)}};
    };
    auto r = transpose((one - two * (y * y + z * z)) * sx, two * (x * y - z * w) * sy, two * (x * z + y * w) * sz,
                       field(0));
    auto s = transpose(two * (x * y + z * w) * sx, (one - two * (x * x + z * z)) * sy, two * (y * z - x * w) * sz,
                       field(1));
    auto u = transpose(two * (x * z - y * w) * sx, two * (y * z + x * w) * sy, (one - two * (x * x + y * y)) * sz,
                       field(2));
    auto v = transpose(_mm512_castsi512_ps(words(meta.material)), _mm512_castsi512_ps(words(meta.color)),
                       _mm512_castsi512_ps(flags), zero);
    auto store = [&](unsigned i, __m512 value) {
        if (i < count && dst[i])
            _mm512_storeu_ps(dst[i], value);
    };
    for (unsigned i = 0; i < 4; ++i) {
        auto lo = _mm512_shuffle_f32x4(r.row[i], s.row[i], 0x44);
        auto hi = _mm512_shuffle_f32x4(r.row[i], s.row[i], 0xee);
        auto ml = _mm512_shuffle_f32x4(u.row[i], v.row[i], 0x44);
        auto mh = _mm512_shuffle_f32x4(u.row[i], v.row[i], 0xee);
        store(i, _mm512_shuffle_f32x4(lo, ml, 0x88));
        store(i + 4, _mm512_shuffle_f32x4(lo, ml, 0xdd));
        store(i + 8, _mm512_shuffle_f32x4(hi, mh, 0x88));
        store(i + 12, _mm512_shuffle_f32x4(hi, mh, 0xdd));
    }
}
}
