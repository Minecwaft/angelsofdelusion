module;
#include <immintrin.h>
export module hoshino:crc;
import std;
import :effects;

export namespace hoshino::crc {
template<std::uint32_t Polynomial>
inline constexpr auto table = [] {
    std::array<std::uint32_t, 256> entries{};
    for (unsigned i = 0; i < entries.size(); ++i) {
        auto c = i;
        for (unsigned bit = 0; bit < 8; ++bit)
            c = (c >> 1) ^ ((c & 1u) ? Polynomial : 0u);
        entries[i] = c;
    }
    return entries;
}();

template<std::uint32_t Polynomial>
constexpr std::uint32_t bytes(std::uint32_t crc, const std::byte *p, std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i)
        crc = (crc >> 8) ^ table<Polynomial>[(crc ^ std::to_integer<unsigned>(p[i])) & 255u];
    return crc;
}

namespace detail {
// x^(bits) mod P, bit-reflected: the folding constants for a distance of `bits`.
template<std::uint32_t Polynomial>
consteval std::uint64_t fold_constant(std::size_t bits) noexcept {
    std::uint32_t c = 0x80000000u;
    for (std::size_t i = 0; i < bits; ++i)
        c = (c & 1u) ? ((c >> 1) ^ Polynomial) : (c >> 1);
    return c;
}

// Reversed low 32 bits of floor(x^64 / P), computed by polynomial long division.
template<std::uint32_t Polynomial> consteval std::uint32_t reciprocal() {
    constexpr auto divisor = (std::uint64_t{1} << 32) | std::bit_reverse(Polynomial);
    auto remainder = static_cast<unsigned __int128>(1) << 64;
    std::uint64_t quotient{};
    for (int i = 32; i >= 0; --i) {
        if (remainder >> (i + 32)) {
            remainder ^= static_cast<unsigned __int128>(divisor) << i;
            quotient |= std::uint64_t{1} << i;
        }
    }
    return std::uint32_t(std::bit_reverse(quotient) >> 31);
}
}

// Barrett reduction of one little-endian word at a time. The processor's
// CRC instruction is specific to Castagnoli and cannot reduce ZIP's polynomial.
template<std::uint32_t Polynomial>
inline std::uint32_t words(std::uint32_t crc, const std::byte *p, std::size_t n) noexcept {
    constexpr auto k = detail::reciprocal<Polynomial>();
    constexpr auto p33 = (std::uint64_t{Polynomial} << 1) | 1u;
    while (n >= 4) {
        std::uint32_t word;
        std::memcpy(&word, p, 4);
        const auto q = std::clmul(word ^ crc, k);
        crc = std::uint32_t(std::clmul(std::uint64_t(q), p33) >> 32);
        p += 4;
        n -= 4;
    }
    return bytes<Polynomial>(crc, p, n);
}

template<std::uint32_t Polynomial, class Reduce>
[[=hoshino::pure]] inline std::uint32_t fold(std::uint32_t crc, const std::byte *p, std::size_t n,
                                            Reduce reduce) noexcept {
    if (n < 128) return reduce(crc, p, n);
    using detail::fold_constant;
    constexpr std::uint64_t kl128 = fold_constant<Polynomial>(128 + 31);
    constexpr std::uint64_t kh128 = fold_constant<Polynomial>(128 - 33);
    constexpr std::uint64_t kl512 = fold_constant<Polynomial>(512 + 31);
    constexpr std::uint64_t kh512 = fold_constant<Polynomial>(512 - 33);
    constexpr std::uint64_t kl1024 = fold_constant<Polynomial>(1024 + 31);
    constexpr std::uint64_t kh1024 = fold_constant<Polynomial>(1024 - 33);
    constexpr std::uint64_t kl2048 = fold_constant<Polynomial>(2048 + 31);
    constexpr std::uint64_t kh2048 = fold_constant<Polynomial>(2048 - 33);

    const __m512i k512 =
        _mm512_broadcast_i32x4(_mm_set_epi64x(static_cast<long long>(kh512), static_cast<long long>(kl512)));
    __m512i acc{};

    if (n >= 256) {
        // Four independent 64-byte lanes hide the VPCLMULQDQ latency.
        __m512i v0 = _mm512_loadu_si512(p);
        v0 = _mm512_xor_si512(v0, _mm512_zextsi128_si512(_mm_cvtsi32_si128(static_cast<int>(crc))));
        __m512i v1 = _mm512_loadu_si512(p + 64);
        __m512i v2 = _mm512_loadu_si512(p + 128);
        __m512i v3 = _mm512_loadu_si512(p + 192);
        p += 256;
        n -= 256;

        if (n >= 256) {
            const __m512i k2048 =
                _mm512_broadcast_i32x4(_mm_set_epi64x(static_cast<long long>(kh2048), static_cast<long long>(kl2048)));
            while (n >= 256) {
                auto fold256 = [&](__m512i &v, const std::byte *q) {
                    const __m512i d = _mm512_loadu_si512(q);
                    // 0x96: three-way XOR in one VPTERNLOGQ.
                    v = _mm512_ternarylogic_epi64(d, _mm512_clmulepi64_epi128(v, k2048, 0x00),
                                                  _mm512_clmulepi64_epi128(v, k2048, 0x11), 0x96);
                };
                fold256(v0, p);
                fold256(v1, p + 64);
                fold256(v2, p + 128);
                fold256(v3, p + 192);
                p += 256;
                n -= 256;
            }
        }

        const __m512i k1024 =
            _mm512_broadcast_i32x4(_mm_set_epi64x(static_cast<long long>(kh1024), static_cast<long long>(kl1024)));
        v2 = _mm512_ternarylogic_epi64(v2, _mm512_clmulepi64_epi128(v0, k1024, 0x00),
                                       _mm512_clmulepi64_epi128(v0, k1024, 0x11), 0x96);
        v3 = _mm512_ternarylogic_epi64(v3, _mm512_clmulepi64_epi128(v1, k1024, 0x00),
                                       _mm512_clmulepi64_epi128(v1, k1024, 0x11), 0x96);
        acc = _mm512_ternarylogic_epi64(v3, _mm512_clmulepi64_epi128(v2, k512, 0x00),
                                        _mm512_clmulepi64_epi128(v2, k512, 0x11), 0x96);
    } else {
        acc = _mm512_loadu_si512(p);
        acc = _mm512_xor_si512(acc, _mm512_zextsi128_si512(_mm_cvtsi32_si128(static_cast<int>(crc))));
        p += 64;
        n -= 64;
    }

    while (n >= 64) {
        const __m512i d = _mm512_loadu_si512(p);
        acc = _mm512_ternarylogic_epi64(d, _mm512_clmulepi64_epi128(acc, k512, 0x00),
                                        _mm512_clmulepi64_epi128(acc, k512, 0x11), 0x96);
        p += 64;
        n -= 64;
    }

    const __m128i k128 = _mm_set_epi64x(static_cast<long long>(kh128), static_cast<long long>(kl128));
    auto fold128 = [&](__m128i x, __m128i y) -> __m128i {
        return _mm_ternarylogic_epi64(y, _mm_clmulepi64_si128(x, k128, 0x00), _mm_clmulepi64_si128(x, k128, 0x11),
                                      0x96);
    };
    __m128i x = fold128(_mm512_castsi512_si128(acc), _mm512_extracti64x2_epi64(acc, 1));
    x = fold128(x, _mm512_extracti64x2_epi64(acc, 2));
    x = fold128(x, _mm512_extracti64x2_epi64(acc, 3));

    while (n >= 16) {
        x = fold128(x, _mm_loadu_si128(reinterpret_cast<const __m128i *>(p)));
        p += 16;
        n -= 16;
    }

    alignas(16) std::byte last[16];
    _mm_store_si128(reinterpret_cast<__m128i *>(last), x);
    return reduce(reduce(0, last, sizeof last), p, n);
}
}

namespace hoshino::crc::detail {
inline constexpr std::uint32_t castagnoli = 0x82f63b78u;

// Raw kernels work on the un-inverted register; the public functions apply ~ on entry and exit.
[[gnu::target("crc32"), gnu::always_inline]] inline std::uint32_t crc32c_hw_raw(std::uint32_t crc, const std::byte *p,
                                                                                 std::size_t n) noexcept {
    while (n >= 8) {
        std::uint64_t chunk;
        std::memcpy(&chunk, p, 8);
        crc = static_cast<std::uint32_t>(__builtin_ia32_crc32di(crc, chunk));
        p += 8;
        n -= 8;
    }
    while (n > 0) {
        crc = __builtin_ia32_crc32qi(crc, static_cast<unsigned char>(*p));
        ++p;
        --n;
    }
    return crc;
}

}

namespace hoshino::crc::kernels {
// Table-driven, usable in constant expressions.
constexpr std::uint32_t crc32c_soft(std::span<const std::byte> data, std::uint32_t seed = 0) noexcept {
    return ~hoshino::crc::bytes<detail::castagnoli>(~seed, data.data(), data.size());
}
// SSE4.2 crc32 instruction, 8 bytes per step. Kept as the benchmark baseline.
[[gnu::target("crc32")]] inline std::uint32_t crc32c_sse42(std::span<const std::byte> data,
                                                           std::uint32_t seed = 0) noexcept {
    return ~detail::crc32c_hw_raw(~seed, data.data(), data.size());
}
// VPCLMULQDQ folding (inputs of 128 bytes or more), SSE4.2 below that.
[[gnu::target("avx512f,avx512vl,vpclmulqdq,pclmul,sse4.2")]] inline std::uint32_t
crc32c_vpclmul(std::span<const std::byte> data, std::uint32_t seed = 0) noexcept {
    return ~hoshino::crc::fold<detail::castagnoli>(~seed, data.data(), data.size(),
        [](std::uint32_t c, const std::byte *p, std::size_t n) noexcept { return detail::crc32c_hw_raw(c, p, n); });
}
}

export namespace hoshino::crc {
// CRC32C of `data`. `seed` is the CRC of the preceding bytes, so
// crc32c(b, crc32c(a)) == crc32c(a ++ b).
[[=hoshino::pure]] constexpr std::uint32_t crc32c(std::span<const std::byte> data, std::uint32_t seed = 0) noexcept {
    if consteval {
        return kernels::crc32c_soft(data, seed);
    } else {
        return kernels::crc32c_vpclmul(data, seed);
    }
}
}
