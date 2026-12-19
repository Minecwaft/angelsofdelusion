module;
#include <immintrin.h>
export module sunna:crypto;
import hoshino;
import std;
import :api;

export namespace sunna {
using block128 = std::array<std::byte, 16>;

class aes128 {
public:
    aes128() = default;
    inline explicit aes128(const block128 &key) noexcept {
        __m128i k = load(key);
        rk_[0] = k;
        k = expand(k, assist(k, 0x01)); rk_[1] = k;
        k = expand(k, assist(k, 0x02)); rk_[2] = k;
        k = expand(k, assist(k, 0x04)); rk_[3] = k;
        k = expand(k, assist(k, 0x08)); rk_[4] = k;
        k = expand(k, assist(k, 0x10)); rk_[5] = k;
        k = expand(k, assist(k, 0x20)); rk_[6] = k;
        k = expand(k, assist(k, 0x40)); rk_[7] = k;
        k = expand(k, assist(k, 0x80)); rk_[8] = k;
        k = expand(k, assist(k, 0x1B)); rk_[9] = k;
        k = expand(k, assist(k, 0x36)); rk_[10] = k;
    }

    inline block128 encrypt(const block128 &in) const noexcept { return store(encrypt(load(in))); }
    inline __m128i encrypt(__m128i x) const noexcept {
        x = _mm_xor_si128(x, rk_[0]);
        for (int r = 1; r < 10; ++r)
            x = _mm_aesenc_si128(x, rk_[r]);
        return _mm_aesenclast_si128(x, rk_[10]);
    }

    inline __m128i round_key(int r) const noexcept { return rk_[r]; }

    static inline __m128i load(const block128 &b) noexcept { return _mm_loadu_si128(reinterpret_cast<const __m128i *>(b.data())); }
    static inline block128 store(__m128i x) noexcept {
        block128 b;
        _mm_storeu_si128(reinterpret_cast<__m128i *>(b.data()), x);
        return b;
    }

private:
    // SubWord(RotWord(w3)) ^ rcon in every column, as AESKEYGENASSIST's high word. AESENCLAST of
    // a state whose four columns are equal skips ShiftRows (a no-op there) and applies SubBytes
    // and the rcon "round key". Used instead of AESKEYGENASSIST, which is microcoded on Zen.
    static inline __m128i assist(__m128i key, int rcon) noexcept {
        const __m128i rot = _mm_setr_epi8(13, 14, 15, 12, 13, 14, 15, 12, 13, 14, 15, 12, 13, 14, 15, 12);
        return _mm_aesenclast_si128(_mm_shuffle_epi8(key, rot), _mm_set1_epi32(rcon));
    }
    static inline __m128i expand(__m128i key, __m128i assist) noexcept {
        assist = _mm_shuffle_epi32(assist, 0xFF);
        key = _mm_xor_si128(key, _mm_slli_si128(key, 4));
        key = _mm_xor_si128(key, _mm_slli_si128(key, 4));
        key = _mm_xor_si128(key, _mm_slli_si128(key, 4));
        return _mm_xor_si128(key, assist);
    }
    __m128i rk_[11]{};
};

// AES-CMAC (RFC 4493) with a fixed key: the subkeys are derived once.
class cmac128 {
public:
    cmac128() = default;
    inline explicit cmac128(const block128 &key) noexcept : aes_(key) {
        const block128 l = aes_.encrypt(block128{});
        k1_ = dbl(l);
        k2_ = dbl(k1_);
    }

    inline block128 operator()(std::span<const std::byte> message) const noexcept {
        const std::size_t n = message.size();
        const std::size_t full = n == 0 ? 0 : (n - 1) / 16; // blocks before the last
        __m128i x = _mm_setzero_si128();
        for (std::size_t i = 0; i < full; ++i)
            x = aes_.encrypt(_mm_xor_si128(x, _mm_loadu_si128(reinterpret_cast<const __m128i *>(message.data() + 16 * i))));
        alignas(16) std::array<std::byte, 16> last{};
        const std::size_t rest = n - 16 * full; // 0..16
        hoshino::copy_bytes_avx512(last.data(), message.data() + 16 * full, rest);
        const bool complete = rest == 16;
        if (!complete) // incomplete (or empty) last block: pad with 10*, use K2
            last[rest] = std::byte{0x80};
        const __m128i m = _mm_xor_si128(_mm_load_si128(reinterpret_cast<const __m128i *>(last.data())),
                                        aes128::load(complete ? k1_ : k2_));
        return aes128::store(aes_.encrypt(_mm_xor_si128(x, m)));
    }

private:
    // Doubling in GF(2^128) on a big-endian block (RFC 4493 §2.3).
    static constexpr block128 dbl(const block128 &in) noexcept {
        block128 out{};
        const bool carry = (std::to_integer<unsigned>(in[0]) & 0x80u) != 0;
        for (std::size_t i = 0; i < 16; ++i) {
            const unsigned next = i + 1 < 16 ? std::to_integer<unsigned>(in[i + 1]) >> 7 : 0u;
            out[i] = static_cast<std::byte>(((std::to_integer<unsigned>(in[i]) << 1) | next) & 0xFFu);
        }
        if (carry)
            out[15] ^= std::byte{0x87};
        return out;
    }
    aes128 aes_;
    block128 k1_{}, k2_{};
};
}

namespace sunna::detail {
// Reverses the bytes of each 128-bit lane: GHASH works on byte-reflected blocks.
inline __m128i bswap(__m128i x) noexcept {
    return _mm_shuffle_epi8(x, _mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15));
}
inline __m512i bswap(__m512i x) noexcept {
    return _mm512_shuffle_epi8(x, _mm512_broadcast_i32x4(_mm_set_epi8(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15)));
}

// Multiplication in GF(2^128) on byte-reflected operands, with reduction (Gueron and Kounavis,
// "Intel Carry-Less Multiplication Instruction and its Usage for Computing the GCM Mode",
// algorithm 5).
inline __m128i gfmul(__m128i a, __m128i b) noexcept {
    __m128i t3 = _mm_clmulepi64_si128(a, b, 0x00), t4 = _mm_clmulepi64_si128(a, b, 0x10);
    __m128i t5 = _mm_clmulepi64_si128(a, b, 0x01), t6 = _mm_clmulepi64_si128(a, b, 0x11);
    t4 = _mm_xor_si128(t4, t5);
    t5 = _mm_slli_si128(t4, 8);
    t4 = _mm_srli_si128(t4, 8);
    t3 = _mm_xor_si128(t3, t5);
    t6 = _mm_xor_si128(t6, t4);
    __m128i t7 = _mm_srli_epi32(t3, 31), t8 = _mm_srli_epi32(t6, 31);
    t3 = _mm_slli_epi32(t3, 1);
    t6 = _mm_slli_epi32(t6, 1);
    __m128i t9 = _mm_srli_si128(t7, 12);
    t8 = _mm_slli_si128(t8, 4);
    t7 = _mm_slli_si128(t7, 4);
    t3 = _mm_or_si128(t3, t7);
    t6 = _mm_or_si128(_mm_or_si128(t6, t8), t9);
    t7 = _mm_xor_si128(_mm_xor_si128(_mm_slli_epi32(t3, 31), _mm_slli_epi32(t3, 30)), _mm_slli_epi32(t3, 25));
    t8 = _mm_srli_si128(t7, 4);
    t7 = _mm_slli_si128(t7, 12);
    t3 = _mm_xor_si128(t3, t7);
    __m128i t2 = _mm_xor_si128(_mm_xor_si128(_mm_srli_epi32(t3, 1), _mm_srli_epi32(t3, 2)), _mm_srli_epi32(t3, 7));
    t3 = _mm_xor_si128(t3, _mm_xor_si128(t2, t8));
    return _mm_xor_si128(t6, t3);
}
inline void mul_acc(__m512i a, __m512i b, __m512i &lo, __m512i &mid, __m512i &hi) noexcept {
    lo = _mm512_xor_si512(lo, _mm512_clmulepi64_epi128(a, b, 0x00));
    mid = _mm512_ternarylogic_epi32(mid, _mm512_clmulepi64_epi128(a, b, 0x10), _mm512_clmulepi64_epi128(a, b, 0x01), 0x96);
    hi = _mm512_xor_si512(hi, _mm512_clmulepi64_epi128(a, b, 0x11));
}
// Gueron's algorithm 5 (bit-reflected operands): shift the product left by one, then reduce
// modulo x^128 + x^7 + x^2 + x + 1, per lane.
inline __m512i reduce(__m512i t3, __m512i t4, __m512i t6) noexcept {
    const __m512i t5 = _mm512_bslli_epi128(t4, 8);
    t4 = _mm512_bsrli_epi128(t4, 8);
    t3 = _mm512_xor_si512(t3, t5);
    t6 = _mm512_xor_si512(t6, t4);
    __m512i t7 = _mm512_srli_epi32(t3, 31), t8 = _mm512_srli_epi32(t6, 31);
    t3 = _mm512_slli_epi32(t3, 1);
    t6 = _mm512_slli_epi32(t6, 1);
    const __m512i t9 = _mm512_bsrli_epi128(t7, 12);
    t8 = _mm512_bslli_epi128(t8, 4);
    t7 = _mm512_bslli_epi128(t7, 4);
    t3 = _mm512_or_si512(t3, t7);
    t6 = _mm512_ternarylogic_epi32(t6, t8, t9, 0xFE);
    t7 = _mm512_ternarylogic_epi32(_mm512_slli_epi32(t3, 31), _mm512_slli_epi32(t3, 30), _mm512_slli_epi32(t3, 25), 0x96);
    t8 = _mm512_bsrli_epi128(t7, 4);
    t7 = _mm512_bslli_epi128(t7, 12);
    t3 = _mm512_xor_si512(t3, t7);
    const __m512i t2 = _mm512_ternarylogic_epi32(_mm512_srli_epi32(t3, 1), _mm512_srli_epi32(t3, 2), _mm512_srli_epi32(t3, 7), 0x96);
    t3 = _mm512_ternarylogic_epi32(t3, t2, t8, 0x96);
    return _mm512_xor_si512(t6, t3);
}
inline __m512i gfmul(__m512i a, __m512i b) noexcept {
    __m512i lo = _mm512_setzero_si512(), mid = lo, hi = lo;
    mul_acc(a, b, lo, mid, hi);
    return reduce(lo, mid, hi);
}
// Byte mask of the first n (0..64) bytes of a 64-byte register.
inline __mmask64 first_bytes(std::size_t n) noexcept { return hoshino::tail_mask(n); }
inline __m128i fold(__m512i v) noexcept {
    const __m128i a = _mm_xor_si128(_mm512_extracti32x4_epi32(v, 0), _mm512_extracti32x4_epi32(v, 1));
    const __m128i b = _mm_xor_si128(_mm512_extracti32x4_epi32(v, 2), _mm512_extracti32x4_epi32(v, 3));
    return _mm_xor_si128(a, b);
}
}

export namespace sunna {
class aes128_gcm {
public:
    using nonce = std::array<std::byte, 12>;
    using tag = std::array<std::byte, 16>;

    aes128_gcm() = default;
    inline explicit aes128_gcm(const block128 &key) noexcept : aes_(key) {
        for (int r = 0; r < 11; ++r)
            rk_[r] = _mm512_broadcast_i32x4(aes_.round_key(r));
        // hp[k] = H^k; hp[0] stands for "no block" (zero) in the lanes below.
        __m128i hp[17];
        hp[0] = _mm_setzero_si128();
        hp[1] = detail::bswap(aes_.encrypt(_mm_setzero_si128()));
        for (int i = 2; i <= 16; ++i)
            hp[i] = detail::gfmul(hp[i - 1], hp[1]);
        h_ = hp[1];
        // hpow_[q - 1]: lanes H^q, H^(q-1), H^(q-2), H^(q-3) (zero below H^1). For m blocks, the
        // register of blocks 4j..4j+3 is multiplied by hpow_[m - 4j - 1].
        for (int q = 1; q <= 16; ++q) {
            __m512i v = _mm512_castsi128_si512(hp[q]);
            v = _mm512_inserti32x4(v, hp[q > 1 ? q - 1 : 0], 1);
            v = _mm512_inserti32x4(v, hp[q > 2 ? q - 2 : 0], 2);
            v = _mm512_inserti32x4(v, hp[q > 3 ? q - 3 : 0], 3);
            hpow_[q - 1] = v;
        }
    }

    // out receives plain.size() bytes of ciphertext.
    inline void seal(const nonce &iv, std::span<const std::byte> aad, std::span<const std::byte> plain,
                     std::span<std::byte> out, tag &t) const noexcept pre(out.size() == plain.size()) {
        __m128i x = _mm_setzero_si128();
        ghash(x, aad.data(), aad.size());
        crypt<true>(iv, x, plain.data(), out.data(), plain.size());
        t = finish(iv, x, aad.size(), plain.size());
    }
    // Decrypts into out and returns whether the tag is authentic. On false, out holds garbage
    // that must not be used.
    inline bool open(const nonce &iv, std::span<const std::byte> aad, std::span<const std::byte> cipher,
                     const tag &t, std::span<std::byte> out) const noexcept pre(out.size() == cipher.size()) {
        __m128i x = _mm_setzero_si128();
        ghash(x, aad.data(), aad.size());
        crypt<false>(iv, x, cipher.data(), out.data(), cipher.size());
        const tag expect = finish(iv, x, aad.size(), cipher.size());
        const __m128i diff = _mm_xor_si128(aes128::load(expect), aes128::load(t));
        return _mm_testz_si128(diff, diff) != 0; // constant time
    }

private:
    // x <- (x ^ block 0) * H^m ^ block 1 * H^(m-1) ^ ... for m (1..16) byte-reversed blocks in d.
    inline __m128i absorb(__m128i x, const __m512i (&d)[4], unsigned m) const noexcept {
        __m512i lo = _mm512_setzero_si512(), mid = lo, hi = lo;
        detail::mul_acc(_mm512_xor_si512(d[0], _mm512_zextsi128_si512(x)), hpow_[m - 1], lo, mid, hi);
        for (unsigned j = 1; j < 4; ++j)
            if (4 * j < m)
                detail::mul_acc(d[j], hpow_[m - 4 * j - 1], lo, mid, hi);
        return detail::fold(detail::reduce(lo, mid, hi));
    }
    inline void ghash(__m128i &x, const std::byte *p, std::size_t n) const noexcept {
        while (n != 0) {
            const std::size_t take = n < 256 ? n : 256;
            __m512i d[4];
            for (unsigned j = 0; j < 4; ++j)
                d[j] = 64 * j < take ? detail::bswap(_mm512_maskz_loadu_epi8(detail::first_bytes(take - 64 * j), p + 64 * j))
                                     : _mm512_setzero_si512();
            x = absorb(x, d, static_cast<unsigned>((take + 15) / 16));
            p += take;
            n -= take;
        }
    }
    // Four registers (sixteen blocks) through AES-128, round by round so the streams overlap.
    inline void encrypt16(__m512i (&b)[4]) const noexcept {
        for (auto &v : b)
            v = _mm512_xor_si512(v, rk_[0]);
        for (int r = 1; r < 10; ++r)
            for (auto &v : b)
                v = _mm512_aesenc_epi128(v, rk_[r]);
        for (auto &v : b)
            v = _mm512_aesenclast_epi128(v, rk_[10]);
    }
    static inline __m128i j0(const nonce &iv) noexcept {
        return _mm_insert_epi8(_mm_maskz_loadu_epi8(0x0FFF, iv.data()), 1, 15);
    }
    // CTR from J0 + 1 and GHASH over the ciphertext in one pass.
    template <bool Encrypt>
    inline void crypt(const nonce &iv, __m128i &x, const std::byte *in, std::byte *out, std::size_t n) const noexcept {
        // Counters kept byte-reversed: the big-endian 32-bit counter is then dword 0 of each lane.
        __m512i ctr = _mm512_add_epi32(_mm512_broadcast_i32x4(detail::bswap(j0(iv))),
                                       _mm512_set_epi32(0, 0, 0, 4, 0, 0, 0, 3, 0, 0, 0, 2, 0, 0, 0, 1));
        const __m512i four = _mm512_set_epi32(0, 0, 0, 4, 0, 0, 0, 4, 0, 0, 0, 4, 0, 0, 0, 4);
        while (n != 0) {
            const std::size_t take = n < 256 ? n : 256;
            __m512i ks[4];
            for (auto &k : ks) {
                k = detail::bswap(ctr);
                ctr = _mm512_add_epi32(ctr, four);
            }
            encrypt16(ks);
            __m512i d[4];
            for (unsigned j = 0; j < 4; ++j) {
                if (64 * j >= take) {
                    d[j] = _mm512_setzero_si512();
                    continue;
                }
                const __mmask64 m = detail::first_bytes(take - 64 * j);
                const __m512i src = _mm512_maskz_loadu_epi8(m, in + 64 * j);
                const __m512i dst = _mm512_xor_si512(src, ks[j]);
                _mm512_mask_storeu_epi8(out + 64 * j, m, dst);
                d[j] = detail::bswap(Encrypt ? _mm512_maskz_mov_epi8(m, dst) : src); // zero-padded ciphertext
            }
            x = absorb(x, d, static_cast<unsigned>((take + 15) / 16));
            in += take;
            out += take;
            n -= take;
        }
    }
    inline tag finish(const nonce &iv, __m128i x, std::size_t aad, std::size_t text) const noexcept {
        const __m128i lengths = _mm_set_epi64x(static_cast<long long>(aad * 8), static_cast<long long>(text * 8));
        x = detail::gfmul(_mm_xor_si128(x, lengths), h_);
        return aes128::store(_mm_xor_si128(detail::bswap(x), aes_.encrypt(j0(iv))));
    }

    aes128 aes_;
    __m512i rk_[11]{};
    __m512i hpow_[16]{};
    __m128i h_{};
};
// Check after all helpers in the class have definitions.
consteval {
    hoshino::pure.on_function_defined(^^aes128_gcm::seal);
    hoshino::pure.on_function_defined(^^aes128_gcm::open);
}


struct session_keys {
    block128 send{}, receive{};
};

using public_key = std::array<std::byte, 64>;  // P-256 point X || Y, big-endian
using private_key = std::array<std::byte, 96>; // X || Y || d, big-endian (CNG ECCPRIVATE blob body)
using shared_secret = std::array<std::byte, 32>;

class ecdh_key {
public:
    ecdh_key() = default;
    [[=std::meta::effects::trusted, =std::meta::effects::performs{std::meta::effect_class::allocate | std::meta::effect_class::deallocate}]]
    static result<ecdh_key> generate() noexcept;
    // Restores a key saved with save(), so a server keeps one identity across restarts.
    [[=std::meta::effects::trusted, =std::meta::effects::performs{std::meta::effect_class::allocate | std::meta::effect_class::deallocate}]]
    static result<ecdh_key> load(const private_key &saved) noexcept;
    [[=std::meta::effects::trusted, =std::meta::effects::performs{std::meta::effect_class::allocate | std::meta::effect_class::deallocate}]]
    result<private_key> save() const noexcept;
    // The x coordinate of d * remote, big-endian. Fails for a point not on the curve.
    [[=std::meta::effects::trusted, =std::meta::effects::performs{std::meta::effect_class::allocate | std::meta::effect_class::deallocate}]]
    result<shared_secret> agree(const public_key &remote) const noexcept;

    inline const public_key &public_bytes() const noexcept { return public_; }
    inline bool valid() const noexcept { return key_ != nullptr; }

private:
    struct release {
        [[=std::meta::effects::trusted, =std::meta::effects::performs{std::meta::effect_class::deallocate}]]
        void operator()(void *handle) const noexcept;
    };
    std::unique_ptr<void, release> key_; // a CNG BCRYPT_KEY_HANDLE
    public_key public_{};
};

inline std::pair<block128, block128> derive_session_keys(const block128 &salt, const shared_secret &shared,
                                                         const public_key &client, const public_key &server) noexcept {
    const cmac128 expand{cmac128{salt}(shared)};
    constexpr char label[] = "sunna v9"; // includes the zero separator
    constexpr std::size_t fixed = sizeof(label) + 2 * sizeof(public_key) + 4;
    std::array<std::byte, 4 + fixed + 16> input{};
    auto *context = input.data() + 4;
    std::memcpy(context, label, sizeof(label));
    std::memcpy(context + sizeof(label), client.data(), client.size());
    std::memcpy(context + sizeof(label) + client.size(), server.data(), server.size());
    context[fixed - 2] = std::byte{1}; // [L] = 00000100, 256 bits big-endian
    const auto k0 = expand(std::span<const std::byte>{context, fixed});
    std::memcpy(context + fixed, k0.data(), k0.size());
    input[3] = std::byte{1};
    const auto c2s = expand(input);
    input[3] = std::byte{2};
    return {c2s, expand(input)};
}

}

// CNG's AES-GCM, the reference the tests and benchmarks compare aes128_gcm with.
namespace sunna::reference {
[[=std::meta::effects::trusted, =std::meta::effects::performs{std::meta::effect_class::allocate | std::meta::effect_class::deallocate}]]
result<void> aes128_gcm_seal(const block128 &key, const aes128_gcm::nonce &iv, std::span<const std::byte> aad,
                             std::span<const std::byte> plain, std::span<std::byte> out, aes128_gcm::tag &t) noexcept;
}

export namespace sunna {
// A cryptographically strong generator: AES-128 over a 128-bit counter, keyed from the system
// generator. Each block gives two 64-bit values.
class random_stream {
public:
    random_stream() = default;
    inline explicit random_stream(const block128 &key) noexcept : aes_(key) {}

    // Keys a new stream from BCryptGenRandom.
    static inline result<random_stream> seeded() noexcept {
        block128 key;
        fill_random(key)??;
        return random_stream{key};
    }

    inline std::uint64_t next() noexcept {
        if (have_ == 0) {
            const __m128i out = aes_.encrypt(_mm_set_epi64x(0, static_cast<long long>(counter_++)));
            buffer_[0] = static_cast<std::uint64_t>(_mm_cvtsi128_si64(out));
            buffer_[1] = static_cast<std::uint64_t>(_mm_extract_epi64(out, 1));
            have_ = 2;
        }
        return buffer_[--have_];
    }
    // A nonzero 32-bit value (connection tags reserve 0 for "none").
    inline std::uint32_t next_tag() noexcept {
        for (;;)
            if (const auto t = static_cast<std::uint32_t>(next()); t != 0)
                return t;
    }

private:
    aes128 aes_;
    std::uint64_t counter_ = 0;
    std::uint64_t buffer_[2]{};
    std::uint32_t have_ = 0;
};
}
