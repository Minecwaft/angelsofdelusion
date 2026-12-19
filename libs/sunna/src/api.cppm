module;
#include <immintrin.h>
// Every kernel uses AVX-512 (BW, VBMI2), VAES, VPCLMULQDQ and BMI2 without a fallback: the
// workspace ISA, which hoshino checks.
export module sunna:api;
import std;
import hoshino;

namespace sunna::detail {
[[gnu::always_inline]] inline void copy_run(const std::byte *src, std::byte *dst,
                                            std::size_t n, std::uint32_t xor_word) noexcept {
    if (!xor_word) { std::memcpy(dst, src, n); return; }
    const __m512i mask = _mm512_set1_epi32(static_cast<int>(xor_word));
    std::size_t i = 0;
    for (; i + 64 <= n; i += 64)
        _mm512_storeu_si512(dst + i, _mm512_xor_si512(_mm512_loadu_si512(src + i), mask));
    for (; i < n; i += 4) {
        std::uint32_t v;
        std::memcpy(&v, src + i, 4);
        v ^= xor_word;
        std::memcpy(dst + i, &v, 4);
    }
}
using hoshino::reflection::reject;

using hoshino::memory::allocation_status;
using hoshino::memory::fixed_array;
}

export namespace sunna {
using hoshino::hash128;
using hoshino::state_hash128;
// The text reported for an error. Every enumerator of `error` carries one, and message() is
// generated from them, so an error cannot be added without its text (the madi.bench pattern).
using hoshino::describe;

// Errors grow with each redesign step; values are not part of the wire protocol.
enum class error : unsigned char {
    system_failed [[=describe{"an operating-system call failed"}]],
    random_unavailable [[=describe{"the system random number generator failed"}]],
    truncated [[=describe{"received bytes end before the value being read"}]],
    no_room [[=describe{"the output buffer is too small"}]],
    malformed [[=describe{"received bytes violate the protocol"}]],
    allocation_failed [[=describe{"startup storage allocation failed"}]],
    capacity_exhausted [[=describe{"a fixed-capacity pool is full"}]],
    invalid_argument [[=describe{"an argument is out of range"}]],
    datagram_too_large [[=describe{"the datagram exceeds the transport budget"}]],
    not_connected [[=describe{"the peer is not connected"}]],
    message_too_large [[=describe{"the message exceeds the configured maximum"}]],
    backpressure [[=describe{"a send window or queue is full; retry after the next flush"}]],
    unknown_peer [[=describe{"the peer handle is stale or was never valid"}]],
    protocol_mismatch [[=describe{"the remote runs a different protocol version or fingerprint"}]],
    server_full [[=describe{"the server has no free peer slot"}]],
    handshake_timeout [[=describe{"the server did not complete the handshake in time"}]],
    crypto_failed [[=describe{"the system cryptography provider (CNG) failed or rejected a key"}]],
    untrusted_server [[=describe{"the server's public key differs from the pinned key"}]],
    socket_failed [[=describe{"Winsock could not create or set up the socket (Registered I/O unavailable?)"}]],
    address_unavailable [[=describe{"the local address is in use or not available on this machine"}]],
};

constexpr std::string_view message(error e) noexcept {
    return hoshino::enum_description(e, "unknown sunna error");
}

template <class T> using result = hoshino::result<T, error>;

using usec = std::chrono::duration<std::uint64_t, std::micro>;

using peer_id = hoshino::handle<struct peer_tag>;

inline usec now() noexcept { return usec{hoshino::clock::since_origin_us()}; }

// Fills `out` from the system CSPRNG (BCryptGenRandom). Used for handshake keys and salts.
[[=std::meta::effects::performs{std::meta::effect_class::io | std::meta::effect_class::nondeterministic}]]
result<void> fill_random([[=std::meta::effects::modifies]] std::span<std::byte> out) noexcept;
}
