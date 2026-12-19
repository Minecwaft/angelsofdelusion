export module sunna_tests.rpc;
import std;
import madi;
import sunna;

namespace sunna_tests::rpc_proto {
struct world {
    std::int64_t position = 0;
    std::uint32_t hits = 0, last_peer_slot = ~0u;
    std::uint8_t phase = 0;
};
struct [[=sunna::wire{}]] move_cmd {
    std::int32_t dx, dy;
};
struct [[=sunna::wire{}]] hit_cmd {
    std::uint32_t target;
    std::uint32_t amount;
};

[[=sunna::rpc{.delivery = sunna::proto::delivery::sequenced, .channel = 0}]]
void move(world &w, const move_cmd &m) noexcept { w.position += m.dx * 1000 + m.dy; }

[[=sunna::rpc{.delivery = sunna::proto::delivery::reliable_ordered, .channel = 1}]]
void hit(world &w, sunna::peer_id from, const hit_cmd &h) noexcept {
    w.hits += h.amount;
    w.last_peer_slot = from.slot;
}

[[=sunna::rpc{.delivery = sunna::proto::delivery::reliable_ordered, .channel = 2, .id = 0x7001}]]
void phase(world &w, std::uint8_t p) noexcept { w.phase = p; }
[[=sunna::rpc{.delivery = sunna::proto::delivery::reliable_ordered, .channel = 1, .id = 0x7002}]]
void message(world &w, const sunna::var_bytes<64> &v) noexcept {
    if (v.length==1) w.position+=unsigned(v.bytes[0]);
}
}

namespace sunna_tests::rpc {
namespace proto = rpc_proto;
using sunna::usec;
using host_t = sunna::host<sunna::bus_endpoint>;
using binding = sunna::rpc_binding<^^rpc_proto, rpc_proto::world, host_t>;

template <class T> std::vector<std::byte> encode(std::uint16_t op, const T &v) {
    std::vector<std::byte> out(2 + sizeof(T));
    std::memcpy(out.data(), &op, 2);
    std::memcpy(out.data() + 2, &v, sizeof(T));
    return out;
}
}

export namespace sunna_tests::rpc {
[[=madi::Suite{"rpc", "send and dispatch over the bus"}]] void exchange() {
    sunna::memory_bus bus;
    const sunna::host_config cfg{.fingerprint = binding::fingerprint};
    auto server = bus.attach().and_then([&](sunna::bus_endpoint e) { return host_t::open(e, cfg); });
    auto client = bus.attach().and_then([&](sunna::bus_endpoint e) {
        auto c = cfg;
        c.accept_incoming = false;
        return host_t::open(e, c);
    });
    madi::REQUIRE!(server.has_value() && client.has_value());
    auto id = client->connect(server->endpoint().local_address(), bus.now());
    madi::REQUIRE!(id.has_value());

    proto::world world;
    auto rpc = sunna::bind_rpc<^^rpc_proto, rpc_proto::world>!(*client);
    static_assert(std::same_as<decltype(rpc), binding>);
    std::size_t handled = 0, errors = 0;
    auto on_server = [&](const sunna::host_event &e) noexcept {
        match (e) {
            case {sunna::message_event: const auto &m} => {
                match (binding::dispatch(world, m.peer, m.channel, m.bytes)) {
                    case {.value: bool known} => { handled += known; }
                    case {.error: _} => { ++errors; }
                };
            }
            case _ => {}
        };
    };
    const auto step = [&] {
        server->service(bus.now(), on_server);
        client->service(bus.now(), [](const sunna::host_event &) noexcept {});
        (void)server->flush(bus.now());
        (void)client->flush(bus.now());
        bus.advance(usec{1'000});
    };
    for (int i = 0; i < 20 && !client->connected(*id); ++i)
        step();
    madi::REQUIRE!(client->connected(*id));

    madi::EXPECT_MATCH!(rpc.send_move(*id, proto::move_cmd{3, 4}), {.value});
    madi::EXPECT_MATCH!(rpc.send_hit(*id, proto::hit_cmd{9, 25}), {.value});
    madi::EXPECT_MATCH!(rpc.send_hit(*id, proto::hit_cmd{9, 17}), {.value});
    madi::EXPECT_MATCH!(rpc.send_phase(*id, std::uint8_t{3}), {.value});
    sunna::var_bytes<64> text{1,{std::byte{7}}};
    madi::EXPECT_MATCH!(rpc.send_message(*id,text), {.value});
    text.length=65;
    madi::EXPECT_MATCH!(rpc.send_message(*id,text), {.error: sunna::error::malformed});
    for (int i = 0; i < 20; ++i)
        step();
    madi::EXPECT!(handled == 5u);
    madi::EXPECT!(errors == 0u);
    madi::EXPECT!(world.position == 3011);
    madi::EXPECT!(world.hits == 42u);
    madi::EXPECT!(world.phase == 3u);
    madi::EXPECT!(world.last_peer_slot != ~0u);
    madi::EXPECT_MATCH!(rpc.send_phase(sunna::peer_id{}, std::uint8_t{1}), {.error: sunna::error::unknown_peer});
}

[[=madi::Suite{"rpc", "opcodes and dispatch edge cases"}]] void edges() {
    static_assert(binding::entries.size() == 4);
    constexpr auto op_move = sunna::rpc_opcode("sunna_tests::rpc_proto::move");
    constexpr auto op_hit = sunna::rpc_opcode("sunna_tests::rpc_proto::hit");
    static_assert(binding::entries[0].opcode == op_move && binding::entries[1].opcode == op_hit);
    static_assert(binding::entries[2].opcode == 0x7001); // explicit .id
    static_assert(binding::fingerprint != sunna::protocol_fingerprint);
    static_assert(binding::fingerprint == sunna::rpc_fingerprint<^^rpc_proto, rpc_proto::world>);

    proto::world w;
    const sunna::peer_id p{5, 1};
    madi::EXPECT_MATCH!(binding::dispatch(w, p, 1, encode(op_hit, proto::hit_cmd{1, 10})), {.value: true});
    madi::EXPECT!(w.hits == 10u && w.last_peer_slot == 5u);
    madi::EXPECT_MATCH!(binding::dispatch(w,p,1,encode(0x7002,std::uint16_t{1})), {.error: sunna::error::truncated});
    madi::EXPECT_MATCH!(binding::dispatch(w, p, 0, encode(op_hit, proto::hit_cmd{1, 10})), {.error: sunna::error::malformed});
    auto shorter = encode(op_hit, proto::hit_cmd{1, 10});
    shorter.pop_back();
    madi::EXPECT_MATCH!(binding::dispatch(w, p, 1, shorter), {.error: sunna::error::malformed});
    madi::EXPECT_MATCH!(binding::dispatch(w, p, 1, encode(std::uint16_t{0x1234}, 0)), {.value: false});
    madi::EXPECT_MATCH!(binding::dispatch(w, p, 1, std::array<std::byte, 1>{}), {.value: false});
    madi::EXPECT!(w.hits == 10u);
}

[[=madi::Suite{"rpc", "effects"}]] void effects() {
    proto::world w;
    const auto bytes = encode(sunna::rpc_opcode("sunna_tests::rpc_proto::hit"), proto::hit_cmd{1, 2});
    const std::span<const std::byte> view(bytes);
    constexpr auto forbid = madi::forbid{madi::allocate, madi::deallocate, madi::io, madi::blocking, madi::throws};
    madi::EXPECT_EFFECTS!(binding::dispatch(w, sunna::peer_id{}, 1, view), forbid);
}
}
