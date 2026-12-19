export module sunna_tests.wire;
import std;
import madi;
import sunna;

namespace sunna_tests::wire {
struct [[=sunna::wire{}]] move_cmd {
    std::int32_t dx, dy;
    std::uint8_t buttons;
    std::array<std::uint8_t, 3> reserved;
};
namespace renamed {
struct [[=sunna::wire{}]] move_cmd {
    std::int32_t dx, dz;
    std::uint8_t buttons;
    std::array<std::uint8_t, 3> reserved;
};
}
namespace reordered {
struct [[=sunna::wire{}]] move_cmd {
    std::int32_t dy, dx;
    std::uint8_t buttons;
    std::array<std::uint8_t, 3> reserved;
};
}
struct [[=sunna::wire{}]] nested {
    std::uint64_t tick;
    move_cmd cmd;
    float weights[2];
    std::uint32_t reserved; // explicit, so the struct has no trailing padding
};
}

export namespace sunna_tests::wire {
[[=madi::Suite{"wire", "round trip"}, =madi::constant]] constexpr void round_trip() {
    std::array<std::byte, 64> buf{};
    sunna::writer w{buf};
    madi::REQUIRE_MATCH!(w.put(nested{99, {-3, 7, 5, {}}, {1.5f, -2.0f}, 0}), {.value});
    madi::REQUIRE_MATCH!(w.put(std::uint16_t{0xBEEF}), {.value});
    madi::EXPECT!(w.size() == sizeof(nested) + 2);

    sunna::reader r{w.written()};
    auto a = r.take<nested>();
    madi::REQUIRE!(a.has_value());
    madi::EXPECT!(a->cmd.dx == -3);
    madi::EXPECT!(a->cmd.dy == 7);
    madi::EXPECT!(a->tick == 99u);
    madi::EXPECT!(a->weights[1] == -2.0f);
    madi::EXPECT_MATCH!(r.take<std::uint16_t>(), {.value: 0xBEEF});
    madi::EXPECT!(r.remaining() == 0u);
}

[[=madi::Suite{"wire", "bounds"}, =madi::constant]] constexpr void bounds() {
    std::array<std::byte, 5> small{};
    sunna::writer w{small};
    madi::EXPECT_MATCH!(w.put(std::uint64_t{1}), {.error: sunna::error::no_room});
    madi::EXPECT!(w.size() == 0u);
    madi::EXPECT_MATCH!(w.put(std::uint32_t{1}), {.value});
    madi::EXPECT_MATCH!(w.put(std::uint16_t{1}), {.error: sunna::error::no_room});

    sunna::reader r{small};
    madi::EXPECT_MATCH!(r.take<std::uint64_t>(), {.error: sunna::error::truncated});
    madi::EXPECT_MATCH!(r.read_bytes(6), {.error: sunna::error::truncated});
    madi::EXPECT!(r.read_bytes(5).has_value());
    madi::EXPECT_MATCH!(sunna::decode<sunna::proto::datagram_header>(small), {.error: sunna::error::truncated});
}

[[=madi::Suite{"wire", "sequence arithmetic"}, =madi::constant]] constexpr void sequences() {
    madi::EXPECT!(sunna::seq_gt(1u, 0u));
    madi::EXPECT!(sunna::seq_gt(0u, 0xFFFFFFFFu));
    madi::EXPECT!(!sunna::seq_gt(0xFFFFFFFFu, 0u));
    madi::EXPECT!(sunna::seq_ge(5u, 5u));
    madi::EXPECT!(sunna::seq_diff(2u, 0xFFFFFFFEu) == 4);
}

[[=madi::Suite{"wire", "fingerprint"}, =madi::constant]] constexpr void fingerprint() {
    using empty = std::array<std::uint8_t, 0>;
    using one = std::array<std::uint8_t, 1>;
    static_assert(sunna::fingerprint_of<empty> != sunna::fingerprint_of<one>);
    static_assert(sunna::fingerprint_of<std::array<empty, 2>> != sunna::fingerprint_of<std::array<one, 2>>);
    static_assert(sunna::fingerprint_of<one> == 0xded2f10554e98744ull);
    static_assert(sunna::fingerprint_of<move_cmd> == 0xe2b9c0d1eafdef8dull);
    madi::EXPECT!(sunna::fingerprint_of<move_cmd> != sunna::fingerprint_of<renamed::move_cmd>);
    madi::EXPECT!(sunna::fingerprint_of<move_cmd> != sunna::fingerprint_of<reordered::move_cmd>);
    madi::EXPECT!(sunna::fingerprint_of<move_cmd, nested> != sunna::fingerprint_of<nested, move_cmd>);
    madi::EXPECT!(sunna::protocol_fingerprint != 0u);
}

[[=madi::Suite{"wire", "framing sizes"}, =madi::constant]] constexpr void framing() {
    using namespace sunna::proto;
    madi::EXPECT!(frame_overhead(delivery::unreliable, false) == 4u);
    madi::EXPECT!(frame_overhead(delivery::reliable_ordered, true) == 20u);
    madi::EXPECT!(max_fragment_payload == 1100u);
    madi::EXPECT!(delivery_of(make_control(delivery::sequenced, true)) == delivery::sequenced);
    madi::EXPECT!(is_fragmented(make_control(delivery::sequenced, true)));
    madi::EXPECT!(!is_fragmented(make_control(delivery::reliable_unordered, false)));
}

[[=madi::Suite{"wire", "datagram checksum"}]] void checksum() {
    sunna::proto::datagram_header h{7, 1, {0}, 0, sunna::proto::packet_kind::data, sunna::proto::flag_checksum, 0};
    std::array<std::byte, 300> body{};
    for (std::size_t i = 0; i < body.size(); ++i)
        body[i] = static_cast<std::byte>(i);
    const auto c = sunna::datagram_checksum(h, body);
    h.check = c;
    madi::EXPECT!(sunna::datagram_checksum(h, body) == c);
    body[123] ^= std::byte{0x10};
    madi::EXPECT!(sunna::datagram_checksum(h, body) != c);
    body[123] ^= std::byte{0x10};
    h.sequence = 2;
    madi::EXPECT!(sunna::datagram_checksum(h, body) != c);
}

[[=madi::Suite{"wire", "checksum in constant evaluation"}]] void checksum_constant() {
    static constexpr std::array<std::byte, 3> body{std::byte{1}, std::byte{2}, std::byte{3}};
    static constexpr sunna::proto::datagram_header h{1, 2, {3}, 4, sunna::proto::packet_kind::ack, 0, 0};
    constexpr auto at_compile_time = sunna::datagram_checksum(h, body);
    madi::EXPECT!(sunna::datagram_checksum(h, body) == at_compile_time);
}

[[=madi::Suite{"wire", "effects"}]] void effects() {
    std::array<std::byte, 64> buf{};
    sunna::writer w{buf};
    sunna::reader r{buf};
    madi::EXPECT_EFFECTS!(w.put(std::uint64_t{1}), madi::forbid{madi::allocate, madi::io, madi::blocking, madi::throws});
    madi::EXPECT_EFFECTS!(r.take<sunna::proto::datagram_header>(), madi::forbid{madi::allocate, madi::io, madi::blocking, madi::throws});
}
}
