module;
#include <immintrin.h>
export module sunna_bench.kernels;
import std;
import hoshino;
import madi.bench;
import sunna;

namespace sunna_bench::kernels {
template <std::size_t N> struct bytes {
    alignas(64) std::array<std::byte, N> data{};
    bytes() noexcept {
        for (std::size_t i = 0; i < N; ++i)
            data[i] = static_cast<std::byte>(i * 131u + 7u);
    }
    void touch() noexcept { data[0] = static_cast<std::byte>(static_cast<unsigned>(data[0]) + 1u); }
};
// AES-128-GCM over one full datagram body.
struct gcm1200 {
    sunna::block128 key{std::byte{0x2B}, std::byte{0x7E}, std::byte{0x15}, std::byte{0x16}};
    sunna::aes128_gcm gcm{key};
    sunna::aes128_gcm::nonce iv{};
    sunna::aes128_gcm::tag tag{};
    bytes<24> aad;
    bytes<1200> in, out;
    gcm1200() noexcept { gcm.seal(iv, aad.data, in.data, out.data, tag); }
};
// Runtime-sized copies, as a datagram body or a log payload sees them. Sizes come from a fixed
// cycle so neither copy sees a constant length.
template <unsigned Max> struct copies {
    bytes<Max + 64> src, dst;
    std::array<unsigned, 64> sizes{};
    unsigned at{};
    copies() noexcept {
        for (unsigned i = 0; i < sizes.size(); ++i)
            sizes[i] = Max == 1200 ? 1200 - (i * 17) % 64 : 1 + (i * 37) % Max;
    }
    std::size_t next() noexcept {
        std::size_t n = sizes[at++ % sizes.size()];
        madi::bench::do_not_optimize!(n);
        return n;
    }
};
// 2 MiB does not fit on the stack; the fixture owns it and is built untimed.
struct state2m {
    std::vector<std::byte> data = std::vector<std::byte>(2u << 20, std::byte{0x3C});
    void touch() noexcept { data[0] = static_cast<std::byte>(static_cast<unsigned>(data[0]) + 1u); }
};
// Historical AES-NI control. Its digest differs from production XXH3-128.
[[gnu::target("aes,sse4.1")]] inline hoshino::hash128 state_hash_aesni(std::span<const std::byte> data,
                                                              std::uint64_t seed = 0) noexcept {
    const __m128i k0 = _mm_set_epi64x(0x13198A2E03707344LL, static_cast<long long>(seed));
    const __m128i k1 = _mm_set_epi64x(0xA5A5A5A55A5A5A5ALL, static_cast<long long>(seed ^ 0x243F6A8885A308D3ULL));
    const __m128i k2 = _mm_set_epi64x(0x94D049BB133111EBLL, static_cast<long long>(seed ^ 0xD6E8FEB86659FD93ULL));
    const __m128i k3 = _mm_set_epi64x(0x9E3779B97F4A7C15LL, static_cast<long long>(seed ^ 0xBF58476D1CE4E5B9ULL));
    const __m128i init = _mm_set1_epi64x(static_cast<long long>(seed ^ data.size()));
    __m128i s0 = init, s1 = init, s2 = init, s3 = init;
    const std::byte *p = data.data();
    std::size_t n = data.size();
    while (n >= 64) {
        s0 = _mm_aesenc_si128(s0, _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i *>(p)), k0));
        s1 = _mm_aesenc_si128(s1, _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i *>(p + 16)), k1));
        s2 = _mm_aesenc_si128(s2, _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i *>(p + 32)), k2));
        s3 = _mm_aesenc_si128(s3, _mm_xor_si128(_mm_loadu_si128(reinterpret_cast<const __m128i *>(p + 48)), k3));
        p += 64;
        n -= 64;
    }
    if (n > 0) {
        alignas(16) std::array<std::byte, 64> tail{};
        std::memcpy(tail.data(), p, n);
        s0 = _mm_aesenc_si128(s0, _mm_xor_si128(_mm_load_si128(reinterpret_cast<const __m128i *>(tail.data())), k0));
        s1 = _mm_aesenc_si128(s1, _mm_xor_si128(_mm_load_si128(reinterpret_cast<const __m128i *>(tail.data() + 16)), k1));
        s2 = _mm_aesenc_si128(s2, _mm_xor_si128(_mm_load_si128(reinterpret_cast<const __m128i *>(tail.data() + 32)), k2));
        s3 = _mm_aesenc_si128(s3, _mm_xor_si128(_mm_load_si128(reinterpret_cast<const __m128i *>(tail.data() + 48)), k3));
    }
    __m128i mix = _mm_aesenc_si128(_mm_xor_si128(s0, s1), _mm_xor_si128(s2, s3));
    mix = _mm_aesenc_si128(mix, _mm_set_epi64x(0x9E3779B97F4A7C15LL, static_cast<long long>(data.size())));
    return hoshino::hash128{static_cast<std::uint64_t>(_mm_cvtsi128_si64(mix)),
                   static_cast<std::uint64_t>(_mm_extract_epi64(mix, 1))};
}
}

export namespace sunna_bench::kernels {
[[=madi::bench::Benchmark{"crc", "sse42 64B"}, =madi::bench::throughput{.bytes = 64}]]
void crc_sse42_64(bytes<64> &b) noexcept {
    b.touch();
    madi::bench::do_not_optimize!(hoshino::crc::kernels::crc32c_sse42(b.data));
}
[[=madi::bench::Benchmark{"crc", "crc32c 64B"}, =madi::bench::throughput{.bytes = 64}, =madi::bench::relative{"crc/sse42 64B"}]]
void crc_64(bytes<64> &b) noexcept {
    b.touch();
    madi::bench::do_not_optimize!(hoshino::crc::crc32c(b.data));
}

[[=madi::bench::Benchmark{"crc", "sse42 1200B"}, =madi::bench::throughput{.bytes = 1200}]]
void crc_sse42_1200(bytes<1200> &b) noexcept {
    b.touch();
    madi::bench::do_not_optimize!(hoshino::crc::kernels::crc32c_sse42(b.data));
}
[[=madi::bench::Benchmark{"crc", "crc32c 1200B"}, =madi::bench::throughput{.bytes = 1200},
  =madi::bench::relative{"crc/sse42 1200B"}]]
void crc_1200(bytes<1200> &b) noexcept {
    b.touch();
    madi::bench::do_not_optimize!(hoshino::crc::crc32c(b.data));
}

[[=madi::bench::Benchmark{"hash", "aesni 2MiB"}, =madi::bench::throughput{.bytes = 2u << 20}]]
void hash_aesni(state2m &s) noexcept {
    s.touch();
    madi::bench::do_not_optimize!(state_hash_aesni(s.data, 0xCAFEBABE));
}
[[=madi::bench::Benchmark{"hash", "state_hash128 2MiB"}, =madi::bench::throughput{.bytes = 2u << 20},
  =madi::bench::relative{"hash/aesni 2MiB"}]]
void hash_xxh3(state2m &s) noexcept {
    s.touch();
    madi::bench::do_not_optimize!(sunna::state_hash128(s.data, 0xCAFEBABE));
}

// hoshino::copy_bytes_avx512 against GCC's inlined memcpy at the same runtime lengths.
// Expose the upper bound after the optimization barrier on the runtime length.
[[=madi::bench::Benchmark{"copy", "memcpy 1-64B"}]]
void copy_memcpy_bounded(copies<64> &c) noexcept {
    std::memcpy(c.dst.data.data() + 3, c.src.data.data() + 1, std::min(c.next(), 64uz));
    madi::bench::do_not_optimize!(c.dst.data);
}
[[=madi::bench::Benchmark{"copy", "copy_bytes 1-64B"}, =madi::bench::relative{"copy/memcpy 1-64B"}]]
void copy_avx512_bounded(copies<64> &c) noexcept {
    hoshino::copy_bytes_avx512(c.dst.data.data() + 3, c.src.data.data() + 1, std::min(c.next(), 64uz));
    madi::bench::do_not_optimize!(c.dst.data);
}
[[=madi::bench::Benchmark{"copy", "memcpy 1-128B"}]]
void copy_memcpy_short(copies<128> &c) noexcept {
    std::memcpy(c.dst.data.data() + 3, c.src.data.data() + 1, c.next());
    madi::bench::do_not_optimize!(c.dst.data);
}
[[=madi::bench::Benchmark{"copy", "copy_bytes 1-128B"}, =madi::bench::relative{"copy/memcpy 1-128B"}]]
void copy_avx512_short(copies<128> &c) noexcept {
    hoshino::copy_bytes_avx512(c.dst.data.data() + 3, c.src.data.data() + 1, c.next());
    madi::bench::do_not_optimize!(c.dst.data);
}
[[=madi::bench::Benchmark{"copy", "memcpy 1137-1200B"}, =madi::bench::throughput{.bytes = 1168}]]
void copy_memcpy_body(copies<1200> &c) noexcept {
    std::memcpy(c.dst.data.data() + 3, c.src.data.data() + 1, c.next());
    madi::bench::do_not_optimize!(c.dst.data);
}
[[=madi::bench::Benchmark{"copy", "copy_bytes 1137-1200B"}, =madi::bench::throughput{.bytes = 1168},
  =madi::bench::relative{"copy/memcpy 1137-1200B"}]]
void copy_avx512_body(copies<1200> &c) noexcept {
    hoshino::copy_bytes_avx512(c.dst.data.data() + 3, c.src.data.data() + 1, c.next());
    madi::bench::do_not_optimize!(c.dst.data);
}

// Include per-datagram key creation in this CNG comparison.
[[=madi::bench::Benchmark{"gcm", "cng seal 1200B"}, =madi::bench::throughput{.bytes = 1200}]]
void gcm_cng_seal(gcm1200 &g) {
    g.in.touch();
    (void)sunna::reference::aes128_gcm_seal(g.key, g.iv, g.aad.data, g.in.data, g.out.data, g.tag);
    madi::bench::do_not_optimize!(g.tag);
}
[[=madi::bench::Benchmark{"gcm", "seal 1200B"}, =madi::bench::throughput{.bytes = 1200}, =madi::bench::relative{"gcm/cng seal 1200B"},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io, madi::bench::blocking}]]
void gcm_seal(gcm1200 &g) noexcept {
    g.in.touch();
    g.gcm.seal(g.iv, g.aad.data, g.in.data, g.out.data, g.tag);
    madi::bench::do_not_optimize!(g.tag);
}
[[=madi::bench::Benchmark{"gcm", "open 1200B"}, =madi::bench::throughput{.bytes = 1200}, =madi::bench::relative{"gcm/seal 1200B"},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io, madi::bench::blocking}]]
void gcm_open(gcm1200 &g) noexcept {
    madi::bench::do_not_optimize!(g.out);
    madi::bench::do_not_optimize!(g.gcm.open(g.iv, g.aad.data, g.out.data, g.tag, g.in.data));
}
}
