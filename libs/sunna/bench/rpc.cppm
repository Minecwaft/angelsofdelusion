export module sunna_bench.rpc;
import std;
import madi.bench;
import sunna;

namespace sunna_bench::rpc_proto {
struct state {
    std::uint64_t accumulator = 0;
};
struct [[=sunna::wire{}]] move_cmd {
    std::uint32_t entity;
    float dx, dy, dz;
};
struct [[=sunna::wire{}]] equip_cmd {
    std::uint32_t entity, weapon;
    std::uint16_t slot, flags;
};
struct [[=sunna::wire{}]] damage_cmd {
    std::uint32_t target, amount;
};
struct [[=sunna::wire{}]] phase_cmd {
    std::uint32_t boss, phase;
};
[[=sunna::rpc{.delivery = sunna::proto::delivery::sequenced, .channel = 0}]]
void on_move(state &s, const move_cmd &m) noexcept { s.accumulator += m.entity + static_cast<std::uint64_t>(m.dx + m.dy + m.dz); }
[[=sunna::rpc{.delivery = sunna::proto::delivery::reliable_ordered, .channel = 1}]]
void on_equip(state &s, const equip_cmd &e) noexcept { s.accumulator += e.entity ^ e.weapon ^ e.slot ^ e.flags; }
[[=sunna::rpc{.delivery = sunna::proto::delivery::reliable_ordered, .channel = 1}]]
void on_damage(state &s, const damage_cmd &d) noexcept { s.accumulator += d.target + d.amount; }
[[=sunna::rpc{.delivery = sunna::proto::delivery::reliable_ordered, .channel = 1}]]
void on_phase(state &s, const phase_cmd &p) noexcept { s.accumulator += p.boss * 17u + p.phase; }
}

namespace sunna_bench::rpc {
namespace proto = rpc_proto;
struct no_host {
    sunna::result<void> send(sunna::peer_id, std::uint8_t, sunna::proto::delivery, sunna::priority,
                             std::span<const std::byte>) noexcept {
        return {};
    }
};
using binding = sunna::rpc_binding<^^rpc_proto, proto::state, no_host>;

consteval std::uint16_t op(std::string_view name) { return sunna::rpc_opcode(name); }
// The same contract as the generated dispatch: result<bool>, malformed for a known opcode on the
// wrong channel or with the wrong size.
sunna::result<bool> manual(proto::state &s, std::uint8_t channel, std::span<const std::byte> bytes) noexcept {
    if (bytes.size() < 2)
        return false;
    std::uint16_t code = 0;
    std::memcpy(&code, bytes.data(), 2);
    const auto *body = bytes.data() + 2;
    const std::size_t n = bytes.size() - 2;
    switch (code) {
    case op("sunna_bench::rpc_proto::on_move"): {
        if (channel != 0 || n != sizeof(proto::move_cmd))
            return std::unexpected(sunna::error::malformed);
        proto::move_cmd m;
        std::memcpy(&m, body, sizeof m);
        proto::on_move(s, m);
        return true;
    }
    case op("sunna_bench::rpc_proto::on_equip"): {
        if (channel != 1 || n != sizeof(proto::equip_cmd))
            return std::unexpected(sunna::error::malformed);
        proto::equip_cmd e;
        std::memcpy(&e, body, sizeof e);
        proto::on_equip(s, e);
        return true;
    }
    case op("sunna_bench::rpc_proto::on_damage"): {
        if (channel != 1 || n != sizeof(proto::damage_cmd))
            return std::unexpected(sunna::error::malformed);
        proto::damage_cmd d;
        std::memcpy(&d, body, sizeof d);
        proto::on_damage(s, d);
        return true;
    }
    case op("sunna_bench::rpc_proto::on_phase"): {
        if (channel != 1 || n != sizeof(proto::phase_cmd))
            return std::unexpected(sunna::error::malformed);
        proto::phase_cmd p;
        std::memcpy(&p, body, sizeof p);
        proto::on_phase(s, p);
        return true;
    }
    default:
        return false;
    }
}

struct equip_message {
    std::array<std::byte, 2 + sizeof(proto::equip_cmd)> bytes{};
    proto::state state{};
    equip_message() noexcept {
        constexpr auto code = op("sunna_bench::rpc_proto::on_equip");
        const proto::equip_cmd cmd{12, 345, 2, 1};
        std::memcpy(bytes.data(), &code, 2);
        std::memcpy(bytes.data() + 2, &cmd, sizeof cmd);
    }
};
}

export namespace sunna_bench::rpc {
[[=madi::bench::Benchmark{"rpc", "manual switch"}]]
void dispatch_manual(equip_message &m) noexcept {
    madi::bench::do_not_optimize!(m.bytes);
    madi::bench::do_not_optimize!(manual(m.state, 1, m.bytes).value_or(false));
    madi::bench::do_not_optimize!(m.state.accumulator);
}
[[=madi::bench::Benchmark{"rpc", "generated dispatch"}, =madi::bench::relative{"rpc/manual switch"},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io, madi::bench::blocking}]]
void dispatch_generated(equip_message &m) noexcept {
    madi::bench::do_not_optimize!(m.bytes);
    madi::bench::do_not_optimize!(binding::dispatch(m.state, sunna::peer_id{}, 1, m.bytes).value_or(false));
    madi::bench::do_not_optimize!(m.state.accumulator);
}
}
