export module sunna_bench.session;
import std;
import hoshino;
import madi.bench;
import sunna;
import sunna_fixture.arena;
import sunna_fixture.meter;

namespace sunna_bench::session {
using sunna::usec;
using sunna::tick;

std::vector<std::byte> noise(std::size_t n, std::uint64_t seed) {
    std::vector<std::byte> v(n);
    for (auto &b : v) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        b = static_cast<std::byte>(seed >> 56);
    }
    return v;
}

struct delta_case {
    std::vector<std::byte> base = noise(16 * 1024, 1), cur = base, out = std::vector<std::byte>(hoshino::delta::sparse_bound(16 * 1024)),
                           delta, decoded = std::vector<std::byte>(16 * 1024);
    delta_case() {
        for (std::size_t i = 0; i < cur.size(); i += 97) // ~1% of the bytes
            cur[i] ^= std::byte{0x5a};
        delta.resize(hoshino::delta::sparse_encode(base, cur, out).value_or(0));
        std::copy_n(out.begin(), delta.size(), delta.begin());
    }
};

struct [[=sunna::wire{}]] pad {
    std::int8_t dx, dy;
    std::uint8_t buttons, reserved;
};
struct [[=sunna::wire{}]] body {
    float x, y, vx, vy;
};
struct world {
    [[=sunna::replicated]] std::array<body, 256> bodies{};
    [[=sunna::replicated]] std::array<std::uint16_t, 256> hp{};
    [[=sunna::replicated]] std::uint32_t frame = 0;
};
struct game {
    using state = world;
    static constexpr auto disclosure = ::sunna::input_disclosure::shared;
    using input = pad;
    static void step(world &w, std::span<const pad> in, tick t) noexcept {
        // Players steer the first entities; the rest drift, and a few take damage each tick.
        for (std::size_t p = 0; p < in.size(); ++p) {
            w.bodies[p].vx += in[p].dx * 0.01f;
            w.bodies[p].vy += in[p].dy * 0.01f;
        }
        for (std::size_t i = 0; i < 64; ++i) {
            w.bodies[i].x += w.bodies[i].vx;
            w.bodies[i].y += w.bodies[i].vy;
        }
        w.hp[t % 256] -= 1;
        ++w.frame;
    }
};

// The host stand-in: eight incoming connections on the first service, then every service
// acknowledges the newest tick for every player and sends one input; send() only counts bytes.
struct stub_host {
    sunna::host_config cfg{};
    tick server_tick = 0;
    std::uint64_t bytes = 0;
    bool joined = false;
    const sunna::host_config &config() const noexcept { return cfg; }
    template <class V> std::size_t service(usec, V &&on_event) noexcept {
        if (!joined) {
            joined = true;
            for (std::uint32_t i = 0; i < 8; ++i)
                on_event(sunna::host_event{sunna::connected_event{sunna::peer_id{i, 1}, {}, true}});
            return 8;
        }
        struct [[=sunna::wire{}]] message {
            std::uint32_t newest, acked, count;
            pad in;
        };
        for (std::uint32_t i = 0; i < 8; ++i) {
            const message m{server_tick + 2, server_tick, 1, pad{1, -1, 0, 0}};
            on_event(sunna::host_event{sunna::message_event{
                sunna::peer_id{i, 1}, 14, sunna::proto::delivery::sequenced,
                std::span<const std::byte>(reinterpret_cast<const std::byte *>(&m), sizeof m)}});
        }
        return 8;
    }
    sunna::result<void> flush(usec) noexcept { return {}; }
    sunna::result<void> send(sunna::peer_id, std::uint8_t, sunna::proto::delivery, sunna::priority,
                             std::span<const std::byte> b) noexcept {
        bytes += b.size();
        return {};
    }
    sunna::result<void> disconnect(sunna::peer_id, std::uint32_t) noexcept { return {}; }
};
using server_t = sunna::server_session<game, stub_host>;

struct server_case {
    stub_host host;
    std::optional<server_t> server;
    usec now{0};
    server_case() {
        host.cfg.peer.unreliable_queue_bytes = sunna::budget_for<game>().server_queue_bytes;
        host.cfg.fingerprint=sunna::session_fingerprint<game>();
        server.emplace(*server_t::open(host));
        auto ignore = [](const auto &) noexcept {};
        for (int i = 0; i < 64; ++i) // join, fill the history window
            tick_once(ignore);
    }
    template <class V> void tick_once(V &ignore) noexcept {
        host.server_tick = server->current_tick();
        now += usec{16'667};
        (void)server->update(now, ignore);
    }
};
}

export namespace sunna_bench::session {
struct traffic_fixture {
    sunna::memory_bus bus{sunna::bus_config{.max_nodes=2}};
    sunna_tests::meter<2> ledger;
    decltype(ledger)::endpoint a=ledger.bind(*bus.attach()),b=ledger.bind(*bus.attach());
    std::array<std::byte,316> sample{};
};
[[=madi::bench::Benchmark{"session","meter 60 datagrams"}, =madi::bench::throughput{.bytes=60*316}]]
void meter_cost(traffic_fixture &f) {
    for(unsigned i=0;i<60;++i) {
        auto r=f.a.send(f.b.local_address(),{},f.sample);
        madi::bench::do_not_optimize!(r);
        f.bus.advance(sunna::usec{16667});
        f.b.receive([](auto &) noexcept {},1);
    }
    madi::bench::do_not_optimize!(f.ledger);
}
// Same eight acknowledging clients as server_tick. Only live bodies move, but
// each snapshot still hashes the entire fixed-width array.
template <unsigned N> struct arena {
    static constexpr auto disclosure = ::sunna::input_disclosure::shared;
    using input = pad;
    struct state {
        [[=sunna::replicated]] std::array<body, N> entities{};
        [[=sunna::replicated]] unsigned live{};
    };
    static void step(state &w, std::span<const input>, tick) noexcept {
        for (unsigned i = 0; i < w.live; ++i) {
            w.entities[i].x += w.entities[i].vx;
            w.entities[i].y += w.entities[i].vy;
        }
    }
};
template <unsigned N> struct arena_case {
    using server = sunna::server_session<arena<N>, stub_host>;
    static constexpr auto budget = sunna::budget_for<arena<N>>();
    stub_host host;
    std::optional<server> sim;
    usec now{};
    explicit arena_case(unsigned pct) {
        host.cfg.peer.max_message_bytes = std::max<std::size_t>(65536, budget.message_bytes());
        host.cfg.peer.unreliable_queue_bytes = budget.server_queue_bytes;
        host.cfg.fingerprint=sunna::session_fingerprint<arena<N>>();
        sim.emplace(*server::open(host));
        auto &w = sim->state();
        w.live = N * pct / 100;
        for (unsigned i = 0; i < w.live; ++i) w.entities[i] = {float(i), float(2 * i), 1.25f, -0.75f};
        run(); // connect
    }
    void run() noexcept {
        host.server_tick = sim->current_tick();
        now += usec{16667};
        sim->update(now, [](const auto &) noexcept {});
        madi::bench::do_not_optimize!(host.bytes);
    }
};
template <unsigned N> inline void send_frame(unsigned pct) {
    static auto low = std::make_unique<arena_case<N>>(10);
    static auto half = std::make_unique<arena_case<N>>(50);
    static auto full = std::make_unique<arena_case<N>>(100);
    (pct == 10 ? low : pct == 50 ? half : full)->run();
}
inline constexpr auto occupancy = madi::bench::cases{std::array{std::tuple{10u}, std::tuple{50u}, std::tuple{100u}}};
[[=madi::bench::Benchmark{"scale", "capacity_256"}, =occupancy]]
void small(unsigned pct) { send_frame<256>(pct); }
[[=madi::bench::Benchmark{"scale", "capacity_1024"}, =occupancy]]
void medium(unsigned pct) { send_frame<1024>(pct); }
[[=madi::bench::Benchmark{"scale", "capacity_4096"}, =occupancy]]
void large(unsigned pct) { send_frame<4096>(pct); }

template <unsigned N> bool audit() {
    for (unsigned pct : {10u, 50u, 100u}) {
        auto f = std::make_unique<arena_case<N>>(pct);
        f->run();
        const auto initial = f->host.bytes;
        auto measured = madi::bench::count([&] {
            for (unsigned t = 0; t < 60; ++t) f->run();
        });
        const auto &stats = f->sim->stats();
        if (!measured || measured->allocations || stats.snapshots_sent != 61 * 8 || stats.send_errors) return false;
        std::println("{} slots {}% live, image {} B, history {} B, first payload {} B/peer, next 60 ticks {} B/peer, queue {} B",
                     N, pct, f->budget.state_bytes, f->budget.history_bytes, initial / 8,
                     (f->host.bytes - initial) / 8, f->budget.server_queue_bytes);
    }
    return true;
}
template<bool Racing> bool compare(int delay) {
    ::arena::run<Racing> base(sunna::reconciliation::replay,delay), subject(sunna::reconciliation::exact,delay);
    for(unsigned i=0;i<512;++i) { base.advance(); subject.advance(); }
    auto audit=madi::bench::count([&] {
        for(unsigned i=0;i<10000;++i) { base.advance(); subject.advance(); }
    });
    if(!audit || !audit->allocations_tracked || audit->allocations ||
       base.players[0]->current()!=subject.players[0]->current()) return false;
    const auto counters=subject.players[0]->stats();
    auto pair=madi::bench::measure_pair([&] { base.advance(); },[&] { subject.advance(); },
        madi::bench::adaptive{.epochs=31,.min_time=std::chrono::microseconds(500),
                           .max_time=std::chrono::seconds(30),.resamples=4096});
    if(!pair || pair->subject.epochs!=31 || !(pair->ratio_ci_low>0)) return false;
    std::println("{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{}", Racing?"racing":"fighting",delay/500,
        "exact",pair->baseline.ns_per_op,
        pair->subject.ns_per_op,pair->ratio,pair->ratio_ci_low,pair->ratio_ci_high,
        counters.resimulated_ticks,counters.skipped_ticks,counters.state_hash_calls,
        counters.snapshots_received,counters.skipped_replays,counters.ticks,
        pair->baseline.p95_ns,pair->subject.p95_ns,pair->baseline.max_ns,pair->subject.max_ns,
        pair->baseline.max_ns,pair->subject.max_ns,audit->allocations,audit->thread_cycles,
        audit->context_switches);
    return true;
}
inline int corrections() {
    std::println("game,rtt_ms,policy,replay_ns,subject_ns,ratio,low,high,replayed,skipped,hashes,snapshots,skipped_replays,ticks,replay_p95,subject_p95,replay_p99,subject_p99,replay_max,subject_max,allocations,cycles,switches");
    for(int delay:{0,20000,40000,75000,125000})
        if(!compare<true>(delay) || !compare<false>(delay)) return 1;
    return 0;
}
inline int footprint() {
    if (!audit<256>() || !audit<1024>() || !audit<4096>()) return 1;
    std::println("Steady-state allocations across 60 ticks per capacity and occupancy, 0");
    return 0;
}

[[=madi::bench::Benchmark{"delta", "scalar encode 16KiB 1%"}, =madi::bench::throughput{.bytes = 16 * 1024}]]
void encode_scalar(delta_case &c) noexcept {
    madi::bench::do_not_optimize!(hoshino::delta::reference::sparse_encode(c.base, c.cur, c.out));
}
[[=madi::bench::Benchmark{"delta", "encode 16KiB 1%"}, =madi::bench::throughput{.bytes = 16 * 1024},
  =madi::bench::relative{"delta/scalar encode 16KiB 1%"},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io, madi::bench::blocking}]]
void encode(delta_case &c) noexcept {
    madi::bench::do_not_optimize!(hoshino::delta::sparse_encode(c.base, c.cur, c.out).value_or(0));
}
[[=madi::bench::Benchmark{"delta", "decode 16KiB 1%"}, =madi::bench::throughput{.bytes = 16 * 1024},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io, madi::bench::blocking}]]
void decode(delta_case &c) noexcept {
    madi::bench::do_not_optimize!(hoshino::delta::sparse_decode(c.base, c.delta, c.decoded).has_value());
}
[[=madi::bench::Benchmark{"session", "server tick 8 clients"}]]
void server_tick(server_case &c) noexcept {
    auto ignore = [](const auto &) noexcept {};
    c.tick_once(ignore);
    madi::bench::do_not_optimize!(c.host.bytes);
}
}
