module;
#include <immintrin.h>
export module hoshino.legacy_hash;
import std;

import hoshino;
export namespace legacy { using hoshino::hash128; }
namespace legacy::detail {
inline constexpr std::array<std::uint8_t, 256> aes_sbox = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16};

constexpr std::uint8_t aes_xtime(std::uint8_t x) noexcept {
    return static_cast<std::uint8_t>((x << 1) ^ ((x & 0x80u) ? 0x1Bu : 0u));
}

// One AESENC round (ShiftRows, SubBytes, MixColumns, AddRoundKey) on little-endian lanes.
constexpr hash128 aesenc_sw(hash128 st, hash128 rk) noexcept {
    std::array<std::uint8_t, 16> s{};
    std::array<std::uint8_t, 16> k{};
    for (int i = 0; i < 8; ++i) {
        s[i] = static_cast<std::uint8_t>((st.lo >> (i * 8)) & 0xFFu);
        s[i + 8] = static_cast<std::uint8_t>((st.hi >> (i * 8)) & 0xFFu);
        k[i] = static_cast<std::uint8_t>((rk.lo >> (i * 8)) & 0xFFu);
        k[i + 8] = static_cast<std::uint8_t>((rk.hi >> (i * 8)) & 0xFFu);
    }
    constexpr std::array<int, 16> shift_idx{0, 5, 10, 15, 4, 9, 14, 3, 8, 13, 2, 7, 12, 1, 6, 11};
    std::array<std::uint8_t, 16> t{};
    for (int i = 0; i < 16; ++i)
        t[i] = aes_sbox[s[shift_idx[i]]];
    std::array<std::uint8_t, 16> out_b{};
    for (int c = 0; c < 4; ++c) {
        const std::uint8_t a0 = t[c * 4 + 0], a1 = t[c * 4 + 1], a2 = t[c * 4 + 2], a3 = t[c * 4 + 3];
        const std::uint8_t u = static_cast<std::uint8_t>(a0 ^ a1 ^ a2 ^ a3);
        out_b[c * 4 + 0] = static_cast<std::uint8_t>(a0 ^ u ^ aes_xtime(static_cast<std::uint8_t>(a0 ^ a1)) ^ k[c * 4 + 0]);
        out_b[c * 4 + 1] = static_cast<std::uint8_t>(a1 ^ u ^ aes_xtime(static_cast<std::uint8_t>(a1 ^ a2)) ^ k[c * 4 + 1]);
        out_b[c * 4 + 2] = static_cast<std::uint8_t>(a2 ^ u ^ aes_xtime(static_cast<std::uint8_t>(a2 ^ a3)) ^ k[c * 4 + 2]);
        out_b[c * 4 + 3] = static_cast<std::uint8_t>(a3 ^ u ^ aes_xtime(static_cast<std::uint8_t>(a3 ^ a0)) ^ k[c * 4 + 3]);
    }
    hash128 res{};
    for (int i = 0; i < 8; ++i) {
        res.lo |= static_cast<std::uint64_t>(out_b[i]) << (i * 8);
        res.hi |= static_cast<std::uint64_t>(out_b[i + 8]) << (i * 8);
    }
    return res;
}

constexpr std::array<std::uint64_t, 8> hash_key(std::uint64_t seed) noexcept {
    return {seed,
            0x13198A2E03707344ULL,
            seed ^ 0x243F6A8885A308D3ULL,
            0xA5A5A5A55A5A5A5AULL,
            seed ^ 0xD6E8FEB86659FD93ULL,
            0x94D049BB133111EBULL,
            seed ^ 0xBF58476D1CE4E5B9ULL,
            0x9E3779B97F4A7C15ULL};
}
inline __m512i hash_key_zmm(std::uint64_t seed) noexcept {
    const auto k = hash_key(seed);
    return _mm512_loadu_si512(k.data());
}
inline hash128 finish_lane(__m512i s, std::uint64_t size) noexcept {
    const __m128i l0 = _mm512_castsi512_si128(s);
    const __m128i l1 = _mm512_extracti64x2_epi64(s, 1);
    const __m128i l2 = _mm512_extracti64x2_epi64(s, 2);
    const __m128i l3 = _mm512_extracti64x2_epi64(s, 3);
    __m128i mix = _mm_aesenc_si128(_mm_xor_si128(l0, l1), _mm_xor_si128(l2, l3));
    mix = _mm_aesenc_si128(mix, _mm_set_epi64x(0x9E3779B97F4A7C15LL, static_cast<long long>(size)));
    return {static_cast<std::uint64_t>(_mm_cvtsi128_si64(mix)), static_cast<std::uint64_t>(_mm_extract_epi64(mix, 1))};
}
}

export namespace legacy {
namespace kernels {
// The software rounds, usable at compile time; state_hash128 uses them under constant evaluation.
constexpr hash128 state_hash_soft(std::span<const std::byte> data, std::uint64_t seed = 0) noexcept {
    const std::array<std::uint64_t, 8> key{seed,
                                           0x13198A2E03707344ULL,
                                           seed ^ 0x243F6A8885A308D3ULL,
                                           0xA5A5A5A55A5A5A5AULL,
                                           seed ^ 0xD6E8FEB86659FD93ULL,
                                           0x94D049BB133111EBULL,
                                           seed ^ 0xBF58476D1CE4E5B9ULL,
                                           0x9E3779B97F4A7C15ULL};
    const std::uint64_t init = seed ^ data.size();
    std::array<hash128, 4> s{hash128{init, init}, hash128{init, init}, hash128{init, init}, hash128{init, init}};
    auto read_u64 = [](const std::byte *q) -> std::uint64_t {
        if consteval {
            std::uint64_t v = 0;
            for (int i = 0; i < 8; ++i)
                v |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(q[i])) << (i * 8);
            return v;
        } else {
            std::uint64_t v;
            std::memcpy(&v, q, 8);
            return v;
        }
    };
    std::size_t idx = 0;
    while (idx + 64 <= data.size()) {
        for (std::size_t l = 0; l < 4; ++l) {
            const std::uint64_t b0 = read_u64(data.data() + idx + l * 16);
            const std::uint64_t b1 = read_u64(data.data() + idx + l * 16 + 8);
            s[l] = detail::aesenc_sw(s[l], {b0 ^ key[l * 2], b1 ^ key[l * 2 + 1]});
        }
        idx += 64;
    }
    if (idx < data.size()) {
        std::array<std::byte, 64> tail{};
        for (std::size_t j = 0; j < data.size() - idx; ++j)
            tail[j] = data[idx + j];
        for (std::size_t l = 0; l < 4; ++l) {
            const std::uint64_t b0 = read_u64(tail.data() + l * 16);
            const std::uint64_t b1 = read_u64(tail.data() + l * 16 + 8);
            s[l] = detail::aesenc_sw(s[l], {b0 ^ key[l * 2], b1 ^ key[l * 2 + 1]});
        }
    }
    const hash128 x0{s[0].lo ^ s[1].lo, s[0].hi ^ s[1].hi};
    const hash128 x1{s[2].lo ^ s[3].lo, s[2].hi ^ s[3].hi};
    const auto mix = detail::aesenc_sw(x0, x1);
    return detail::aesenc_sw(mix, {data.size(), 0x9E3779B97F4A7C15ULL});
}
}

constexpr hash128 state_hash128(std::span<const std::byte> data, std::uint64_t seed = 0) noexcept {
    if consteval {
        return kernels::state_hash_soft(data, seed);
    } else {
        const __m512i key = detail::hash_key_zmm(seed);
        __m512i s = _mm512_set1_epi64(static_cast<long long>(seed ^ data.size()));
        const std::byte *p = data.data();
        std::size_t n = data.size();
        for (; n >= 64; p += 64, n -= 64)
            s = _mm512_aesenc_epi128(s, _mm512_xor_si512(_mm512_loadu_si512(p), key));
        if (n > 0) {
            const __m512i tail = _mm512_maskz_loadu_epi8((__mmask64{1} << n) - 1, p);
            s = _mm512_aesenc_epi128(s, _mm512_xor_si512(tail, key));
        }
        return detail::finish_lane(s, data.size());
    }
}

// The four-lane stream hash (see the header comment). `total` is the stream's
// length, known before the first byte (a sizing pass); feed() accepts it in any pieces.
class lane_hasher {
public:
    inline lane_hasher(std::uint64_t seed, std::uint64_t total) noexcept : seed_(seed), total_(total) {
        const std::uint64_t blocks = (total + 63) / 64;
        for (std::uint32_t k = 0; k < 4; ++k) {
            const std::uint64_t count = blocks > k ? (blocks - 1 - k) / 4 + 1 : 0;
            std::uint64_t size = count * 64;
            if (count != 0 && (blocks - 1) % 4 == k && total % 64 != 0)
                size -= 64 - total % 64; // this lane holds the partial last block
            size_[k] = size;
            key_[k] = detail::hash_key_zmm(seed + k);
            s_[k] = _mm512_set1_epi64(static_cast<long long>((seed + k) ^ size));
        }
    }

    inline void feed(const void *data, std::size_t n) noexcept {
        const auto *p = static_cast<const std::byte *>(data);
        fed_ += n;
        if (carry_n_ != 0) {
            const std::size_t take = std::min<std::size_t>(64 - carry_n_, n);
            std::memcpy(carry_.data() + carry_n_, p, take);
            carry_n_ += static_cast<std::uint32_t>(take);
            p += take;
            n -= take;
            if (carry_n_ < 64)
                return;
            block(carry_.data());
            carry_n_ = 0;
        }
        while (n >= 64 && (blocks_ & 3) != 0) {
            block(p);
            p += 64;
            n -= 64;
        }
        if (n >= 256) {
            __m512i s0 = s_[0], s1 = s_[1], s2 = s_[2], s3 = s_[3];
            const __m512i k0 = key_[0], k1 = key_[1], k2 = key_[2], k3 = key_[3];
            for (; n >= 256; p += 256, n -= 256) {
                s0 = _mm512_aesenc_epi128(s0, _mm512_xor_si512(_mm512_loadu_si512(p), k0));
                s1 = _mm512_aesenc_epi128(s1, _mm512_xor_si512(_mm512_loadu_si512(p + 64), k1));
                s2 = _mm512_aesenc_epi128(s2, _mm512_xor_si512(_mm512_loadu_si512(p + 128), k2));
                s3 = _mm512_aesenc_epi128(s3, _mm512_xor_si512(_mm512_loadu_si512(p + 192), k3));
                blocks_ += 4;
            }
            s_[0] = s0, s_[1] = s1, s_[2] = s2, s_[3] = s3;
        }
        for (; n >= 64; p += 64, n -= 64)
            block(p);
        if (n != 0) {
            std::memcpy(carry_.data(), p, n);
            carry_n_ = static_cast<std::uint32_t>(n);
        }
    }

    // The digest; pre: exactly `total` bytes were fed.
    inline hash128 finish() noexcept pre(fed_ == total_) {
        if (carry_n_ != 0) {
            std::memset(carry_.data() + carry_n_, 0, 64 - carry_n_);
            block(carry_.data());
            carry_n_ = 0;
        }
        std::array<hash128, 4> lanes;
        for (std::uint32_t k = 0; k < 4; ++k)
            lanes[k] = detail::finish_lane(s_[k], size_[k]);
        return state_hash128(std::as_bytes(std::span{lanes}), seed_);
    }

private:
    inline void block(const std::byte *p) noexcept {
        const std::uint32_t k = static_cast<std::uint32_t>(blocks_ & 3);
        s_[k] = _mm512_aesenc_epi128(s_[k], _mm512_xor_si512(_mm512_loadu_si512(p), key_[k]));
        ++blocks_;
    }

    __m512i s_[4];
    __m512i key_[4];
    alignas(64) std::array<std::byte, 64> carry_{};
    std::array<std::uint64_t, 4> size_{};
    std::uint64_t seed_ = 0, total_ = 0, fed_ = 0, blocks_ = 0;
    std::uint32_t carry_n_ = 0;
};

// lane_hasher over a materialized stream (the reference definition, for tests and tools).
inline hash128 lane_hash(std::span<const std::byte> stream, std::uint64_t seed) noexcept {
    lane_hasher h(seed, stream.size());
    h.feed(stream.data(), stream.size());
    return h.finish();
}
}
