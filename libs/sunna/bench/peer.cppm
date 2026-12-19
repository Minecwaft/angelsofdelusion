export module sunna_bench.peer;
import std;
import madi.bench;
import sunna;

namespace sunna_bench::peer {
using sunna::usec;

struct pair {
    // Defaults to a plaintext pair; sealed_pair seals both directions.
    sunna::memory_bus bus{};
    sunna::bus_endpoint ea = *bus.attach(), eb = *bus.attach();
    sunna::peer a=*sunna::peer::create(), b=*sunna::peer::create();
    std::array<std::byte, 64> message{};
    std::size_t delivered = 0;

    pair() {
        a.open(eb.local_address(), 2, bus.now());
        b.open(ea.local_address(), 1, bus.now());
    }
    explicit pair(bool sealed) : pair() {
        if (sealed) {
            a.secure({{std::byte{1}}, {std::byte{2}}});
            b.secure({{std::byte{2}}, {std::byte{1}}});
        }
    }
    template <class Deliver> void pump(sunna::bus_endpoint &e, sunna::peer &p, Deliver &&deliver) noexcept {
        e.receive([&](const sunna::datagram_view &v) noexcept {
            sunna::reader r{v.bytes};
            sunna::proto::datagram_header h;
            if (!r.read(h))
                return;
            p.receive(h, r.rest(), bus.now(), deliver);
        }, 64);
    }
};
struct sealed_pair : pair {
    sealed_pair() : pair(true) {}
};
template <class F> void cycle(F &f) noexcept {
    f.bus.advance(usec{500});
    for (int i = 0; i < 32; ++i) {
        f.message[0] = static_cast<std::byte>(i);
        (void)f.a.send(0, sunna::proto::delivery::reliable_ordered, sunna::priority::normal, f.message);
    }
    (void)f.a.flush(f.ea, f.bus.now());
    f.bus.advance(usec{0});
    f.pump(f.eb, f.b, [&](std::uint8_t, sunna::proto::delivery, std::span<const std::byte> m) noexcept {
        f.delivered += m.size();
    });
    (void)f.b.flush(f.eb, f.bus.now()); // the acknowledgement (ack_delay 0)
    f.pump(f.ea, f.a, [](std::uint8_t, sunna::proto::delivery, std::span<const std::byte>) noexcept {});
    madi::bench::do_not_optimize!(f.delivered);
}
}

export namespace sunna_bench::peer {
[[=madi::bench::Benchmark{"peer", "coalesce 32x64B"}, =madi::bench::throughput{.items = 32, .bytes = 32 * 64}]]
void coalesce(pair &f) noexcept { cycle(f); }
// The same cycle with both directions sealed: the data datagram and the acknowledgement are
// each sealed and opened once.
[[=madi::bench::Benchmark{"peer", "coalesce sealed 32x64B"}, =madi::bench::throughput{.items = 32, .bytes = 32 * 64},
  =madi::bench::relative{"peer/coalesce 32x64B"}]]
void coalesce_sealed(sealed_pair &f) noexcept { cycle(f); }
}
