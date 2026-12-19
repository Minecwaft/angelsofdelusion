export module sunna:wire;
import std;
import hoshino;
import :api;

static_assert(std::endian::native == std::endian::little, "sunna's wire encoding is little-endian");

export namespace sunna {
struct wire;
}

export namespace sunna {
// Class annotation: `struct [[=sunna::wire{}]] header { ... };`. Completion fails to compile when
// the type could not be sent as its object bytes (hoshino::wire_policy below).
struct wire {
    consteval void on_complete(std::meta::info cls) const;
};
}

namespace sunna::detail {
using hoshino::reflection::is_std_array;
using hoshino::reflection::padding_free;
// Bases are allowed: their bytes are part of the object image and are checked like members.
inline constexpr hoshino::wire_policy policy{.marker = ^^::sunna::wire, .allow_bases = true};
consteval bool has_wire_annotation(std::meta::info type) {
    using namespace std::meta;
    return is_class_type(type) && !annotations_of_with_type(type, ^^::sunna::wire).empty();
}
// Why `type` may not appear in a wire struct, or empty when it may.
consteval std::string wire_violation(std::meta::info type) { return hoshino::wire_violation(type, policy); }
}

export namespace sunna {
consteval void wire::on_complete(std::meta::info cls) const { hoshino::require_wire(cls, detail::policy, "[[=sunna::wire]]"); }

template <class T>
concept wire_type = std::is_trivially_copyable_v<T> && (detail::wire_violation(^^T).empty());


// Bounds-checked readers and writers over caller-owned bytes: hoshino's, reporting
// error::truncated and error::no_room.
struct wire_errors {
    using error = sunna::error;
    static constexpr sunna::error make(hoshino::binary_error e, std::size_t, std::uint64_t = 0, std::uint64_t = 0) noexcept {
        return e == hoshino::binary_error::no_room ? sunna::error::no_room : sunna::error::truncated;
    }
};
using writer = hoshino::byte_writer<wire_errors>;
using reader = hoshino::byte_reader<wire_errors>;

template <wire_type T> constexpr result<T> decode(std::span<const std::byte> in) noexcept { return reader{in}.take<T>(); }

using hoshino::seq_diff;
using hoshino::seq_gt;
using hoshino::seq_ge;
}

export namespace sunna::proto {
inline constexpr std::uint8_t version = 9; // AES-CMAC session key derivation
inline constexpr std::size_t datagram_budget = 1200; // UDP payload bytes; safe for IPv6 minimum MTU paths
inline constexpr std::size_t max_channels = 16;
inline constexpr std::size_t max_fragments = 256;

enum class packet_kind : std::uint8_t {
    data = 0,
    ack = 1,
    syn = 2,
    cookie = 3,
    accept = 4,
    ping = 5,
    pong = 6,
    disconnect = 7,
    refuse = 8, // server -> client during the handshake
};

enum class delivery : std::uint8_t {
    unreliable = 0,          // may be lost, duplicated or reordered
    sequenced = 1,           // may be lost; stale arrivals are dropped
    reliable_unordered = 2,  // exactly once, any order
    reliable_ordered = 3,    // exactly once, in send order per channel
};

inline constexpr std::uint8_t flag_checksum = 0x01;  // `check` holds the folded CRC32C
inline constexpr std::uint8_t flag_encrypted = 0x02; // body is AES-GCM sealed; 16-byte tag at the end
inline constexpr std::uint8_t flag_ack = 0x04;       // ack_seq and ack_bits are valid

inline constexpr std::size_t ack_history = 512;
using ack_window=std::array<std::uint64_t,ack_history/64>;
struct [[=sunna::wire{}]] datagram_header {
    std::uint32_t conn_tag;  // the receiver's connection tag (0 during the handshake)
    std::uint32_t sequence;  // per-direction datagram sequence
    ack_window ack_bits;  // bit i: sequence ack_seq - 1 - i was received
    std::uint32_t ack_seq;   // newest sequence received from the other side
    packet_kind kind;
    std::uint8_t flags;
    std::uint16_t check;     // folded CRC32C with this field zeroed, when flag_checksum is set
};
static_assert(sizeof(datagram_header) == 80);

inline constexpr std::uint8_t control_delivery_mask = 0x03;
inline constexpr std::uint8_t control_fragmented = 0x04;

struct [[=sunna::wire{}]] frame_header {
    std::uint8_t control;
    std::uint8_t channel;
    std::uint16_t length;
};

struct [[=sunna::wire{}]] fragment_header {
    std::uint32_t message_id;
    std::uint16_t index;
    std::uint16_t count;
    std::uint32_t total_bytes;
};

constexpr std::uint8_t make_control(delivery d, bool fragmented) noexcept {
    return static_cast<std::uint8_t>(std::to_underlying(d) | (fragmented ? control_fragmented : 0));
}
constexpr delivery delivery_of(std::uint8_t control) noexcept {
    return static_cast<delivery>(control & control_delivery_mask);
}
constexpr bool is_fragmented(std::uint8_t control) noexcept { return (control & control_fragmented) != 0; }

constexpr std::size_t frame_overhead(delivery d, bool fragmented) noexcept {
    return sizeof(frame_header) + (d == delivery::unreliable ? 0 : sizeof(std::uint32_t)) +
           (fragmented ? sizeof(fragment_header) : 0);
}
// ACK-only datagrams can repeat sequence numbers. Use a separate packet number per direction for GCM.
enum class security : std::uint8_t { none = 0, aes128_gcm = 1 };
inline constexpr std::size_t seal_overhead = sizeof(std::uint64_t) + 16;
inline constexpr std::size_t max_datagram = datagram_budget + seal_overhead;
inline constexpr std::size_t path_mtu = 1232;
static_assert(max_datagram <= path_mtu);

inline constexpr std::uint64_t magic = 0x32'33'39'41'4E'4E'55'53; // "SUNNA932" little-endian

enum class refuse_reason : std::uint8_t {
    protocol_mismatch = 1, // version or fingerprint differs
    server_full = 2,
    retry = 3, // the server tag collided; send a fresh syn
};

struct [[=sunna::wire{}]] syn_body {
    std::uint64_t magic;
    std::uint64_t fingerprint;
    std::uint64_t client_salt; // random per attempt; echoed by every reply
    std::uint32_t client_tag;  // the tag the server must put on datagrams to the client
    std::uint8_t version;
    security mode; // both ends must use the same
    std::array<std::uint8_t, 98> padding; // to 128 bytes: anti-amplification
};
static_assert(sizeof(syn_body) == 128);

struct [[=sunna::wire{}]] cookie_body {
    std::uint64_t client_salt;
    std::uint64_t cookie; // CMAC(server key, client address, salt, both tags, bucket, fingerprint)
    std::uint32_t server_tag;
    std::uint32_t bucket; // the 4-second time bucket the cookie was made in
    std::array<std::byte, 64> server_key; // P-256 X || Y (encryption only)
};

struct [[=sunna::wire{}]] [[gnu::explicit_padding, gnu::size_le(112), gnu::align_eq(8)]] accept_body {
    std::uint64_t magic;
    std::uint64_t fingerprint;
    std::uint64_t client_salt;
    std::uint64_t cookie;
    std::uint32_t client_tag;
    std::uint32_t server_tag;
    std::uint32_t bucket;
    std::uint8_t version;
    security mode;
    alignas(4) std::array<std::byte, 64> client_key; // P-256 X || Y (encryption only)
};

struct [[=sunna::wire{}]] [[gnu::explicit_padding, gnu::size_le(16), gnu::align_eq(8)]] refuse_body {
    std::uint64_t client_salt;
    refuse_reason reason;
};

// Largest fragment payload: every fragment uses the worst-case framing so the stride is fixed.
inline constexpr std::size_t max_fragment_payload =
    datagram_budget - sizeof(datagram_header) - frame_overhead(delivery::reliable_ordered, true);
}

namespace sunna::detail {
using fnv = hoshino::fnv64;
using hoshino::fold_type;

consteval std::uint64_t namespace_fingerprint(std::meta::info ns) {
    using namespace std::meta;
    fnv f;
    f.add(identifier_of(ns));
    for (auto m : members_of(ns, access_context::unchecked())) {
        if (is_type(m) && (is_enum_type(m) || has_wire_annotation(m)))
            fold_type(f, m);
    }
    return f.h;
}
}

export namespace sunna {
// Fingerprint of a set of wire types, for application protocols layered on sunna.
template <class... T> inline constexpr std::uint64_t fingerprint_of = hoshino::type_fingerprint<T...>;

// Fingerprint of sunna's own transport protocol (everything in sunna::proto plus the version).
inline constexpr std::uint64_t protocol_fingerprint = [] consteval {
    detail::fnv f;
    f.add(proto::version);
    f.add(detail::namespace_fingerprint(^^proto));
    return f.h;
}();

constexpr bool checksum_ok(const proto::datagram_header &header, std::span<const std::byte> body) noexcept;

// The 16-bit datagram checksum: CRC32C over the header (check zeroed) and the body, folded.
constexpr std::uint16_t datagram_checksum(proto::datagram_header header, std::span<const std::byte> body) noexcept {
    header.check = 0;
    const auto bytes = std::bit_cast<std::array<std::byte, sizeof header>>(header);
    const std::uint32_t full = hoshino::crc::crc32c(body, hoshino::crc::crc32c(bytes));
    return static_cast<std::uint16_t>((full ^ (full >> 16)) & 0xFFFFu);
}
constexpr bool checksum_ok(const proto::datagram_header &header, std::span<const std::byte> body) noexcept {
    return (header.flags & proto::flag_checksum) == 0 || datagram_checksum(header, body) == header.check;
}
}

export namespace sunna {
template<unsigned Max> struct var_bytes {
    static_assert(Max<=65535);
    std::uint16_t length{};
    std::array<std::byte,Max> bytes{};
    result<std::size_t> encode(std::span<std::byte> dst) const noexcept {
        if(length>Max) return std::unexpected(error::malformed);
        if(dst.size()<2u+length) return std::unexpected(error::no_room);
        writer out{dst};
        out.put_le(length)??;
        out.put_bytes(std::span(bytes).first(length))??;
        return out.size();
    }
    static result<var_bytes> decode(std::span<const std::byte> src) noexcept {
        reader in{src};
        auto size=in.read_le<std::uint16_t>()??;
        if(size>Max || in.remaining()>size) return std::unexpected(error::malformed);
        auto payload=in.read_bytes(size)??;
        var_bytes value{};
        value.length=size;
        if(size) std::memcpy(value.bytes.data(),payload.data(),size);
        return value;
    }
};
}

// The two delivery bits exhaust all four alternatives. Fragmentation is
// orthogonal to delivery and does not consume another byte on the wire.
template <> struct std::alternative_traits<sunna::proto::frame_header> {
    static constexpr std::alternative_info alternatives[]{^^bool, ^^bool, ^^bool, ^^bool};
    static constexpr bool has_residual_states = false;
    static constexpr sunna::proto::delivery index(sunna::proto::frame_header h) noexcept {
        return sunna::proto::delivery_of(h.control);
    }
    template <sunna::proto::delivery, class Self> static constexpr bool get(Self &&h) noexcept {
        return sunna::proto::is_fragmented(h.control);
    }
};
