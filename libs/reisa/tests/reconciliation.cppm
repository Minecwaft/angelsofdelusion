export module reisa_tests.reconciliation;
import madi;
import std;
import reisa;
import reisa.sunna;
import sunna;
import madi.bench;

export namespace reisa_tests::reconciliation {
struct [[=reisa::replicated{}]] player {
    int x, y;
    unsigned slot;
};
struct [[=sunna::wire{}]] pad {
    int dx, dy;
};
using arena = reisa::world<reisa::schema<player, reisa::capacity<8>>>;
struct simulation {
    static constexpr bool verify_snapshots = true;
    static constexpr auto disclosure = sunna::input_disclosure::shared;
    using input = pad;
    static void step(arena &w, std::span<const pad> in, sunna::tick) noexcept {
        w.query<reisa::write<player>>().each([&](player &p) {
            if (p.slot >= in.size())
                return;
            auto move = [](int a, int d) {
                return std::clamp(std::clamp(a, -100, 100) + std::clamp(d, -1, 1), -100, 100);
            };
            p.x = move(p.x, in[p.slot].dx);
            p.y = move(p.y, in[p.slot].dy);
        });
    }
};
using game = reisa::replicated_game<arena, simulation>;
static_assert(sunna::verify_snapshots<game>);
constexpr sunna::session_config config{.max_players = 2,
                                       .history = 128,
                                       .prediction_diagnostics = true,
                                       .cadence = {60, 1},
                                       .retain_debt = true,
                                       .prediction_window = 8};
inline reisa::result<arena> create(reisa::trace_ref trace = {}) {
    auto w = arena::open({.max_tables = 4, .trace = trace})??;
    w.spawn(player{-20, 0, 0})??;
    w.spawn(player{20, 0, 1})??;
    return w;
}
template <class Client> inline bool restore_confirmed(const Client &c, arena &scratch) noexcept {
    auto image = game::bind(scratch);
    if (!image)
        return false;
    auto tick = c.copy_confirmed(*image);
    return tick && game::restore(*image, *tick);
}
struct report {
    reisa::hash128 digest{};
    unsigned ticks{}, checks{};
    std::uint64_t replayed{}, allocations{};
    bool passed{};
};
constexpr sunna::link_profile impaired{.loss_ppm = 50000,
                                       .burst_enter_ppm = 3000,
                                       .burst_exit_ppm = 400000,
                                       .latency = sunna::usec{25000},
                                       .jitter = sunna::usec{3000},
                                       .reorder_ppm = 10000,
                                       .reorder_delay = sunna::usec{25000},
                                       .duplicate_ppm = 5000};
inline report soak(unsigned ticks, sunna::link_profile profile = impaired) {
    using host = sunna::host<sunna::bus_endpoint>;
    using server = sunna::server_session<game, host>;
    using client = sunna::client_session<game, host>;
    report r{};
    sunna::memory_bus bus({.seed = 42, .max_nodes = 3, .link = profile});
    auto cfg = sunna::host_config_for<game>(config, {.max_peers = 2});
    auto world = create(), replay = create(), scratch = create();
    if (!scratch)
        return r;
    std::array<reisa::hash128, config.history> hashes{};
    unsigned seen[2]{};
    if (!cfg || !world || !replay)
        return r;
    auto h = bus.attach().and_then([&](auto e) { return host::open(e, *cfg); });
    if (!h)
        return r;
    auto s = server::open_with(*h, config, game::fill(*world));
    if (!s)
        return r;
    cfg->accept_incoming = false;
    std::array worlds{create(), create()};
    std::array<std::optional<host>, 2> hosts;
    std::array<std::optional<client>, 2> clients;
    for (unsigned i = 0; i < 2; ++i) {
        auto c = bus.attach().and_then([&](auto e) { return host::open(e, *cfg); });
        if (!c || !worlds[i])
            return r;
        hosts[i].emplace(std::move(*c));
        auto id = hosts[i]->connect(h->endpoint().local_address(), bus.now());
        if (!id)
            return r;
        auto session = client::open_with(*hosts[i], *id, config, game::fill(*worlds[i]));
        if (!session)
            return r;
        clients[i].emplace(std::move(*session));
    }
    auto pump = [&]() {
        auto any = [](const auto &) noexcept {};
        (void)s->update(bus.now(), any);
        if (!s->status())
            return false;
        while (r.ticks < s->current_tick()) {
            auto in = s->inputs_at(++r.ticks);
            if (!in)
                return false;
            simulation::step(*replay, *in, r.ticks);
        }
        hashes[r.ticks % config.history] = r.digest = reisa::world_hash(*world);
        if (r.digest != reisa::world_hash(*replay))
            return false;
        for (unsigned i = 0; i < 2; ++i) {
            auto &c = *clients[i];
            unsigned t = c.current_tick() + 1;
            c.submit(r.ticks + 120 < ticks ? pad{int((t / 7 + i) % 3) - 1, int((t / 13 + 2 * i) % 3) - 1} : pad{});
            (void)c.update(bus.now(), any);
            if (!c.status() || c.stats().desyncs || c.stats().malformed ||
                c.current_tick() - c.server_tick() > config.prediction_window)
                return false;
            if (c.ready() && c.server_tick() != seen[i]) {
                seen[i] = c.server_tick();
                if (!restore_confirmed(c, *scratch) ||
                    reisa::world_hash(*scratch) != hashes[seen[i] % config.history])
                    return false;
            }
            if (r.ticks + 30 >= ticks && r.ticks > 200) {
                auto a = s->hash_at(c.server_tick()), b = c.predicted_hash(c.server_tick());
                if (!c.ready() || !a || !b || *a != *b || reisa::world_hash(*worlds[i]) != r.digest)
                    return false;
                ++r.checks;
            }
        }
        bus.advance(sunna::usec{5000});
        return true;
    };
    if (ticks < 300 || ticks > 3600000)
        return r;
    for (unsigned i = 0; i < 600 && r.ticks < 120; ++i)
        if (!pump())
            return r;
    if (r.ticks < 120)
        return r;
    bool ok = true;
    auto audit = madi::bench::count([&] {
        for (unsigned i = 0; i < ticks * 4 && r.ticks < ticks; ++i)
            if (!pump()) {
                ok = false;
                break;
            }
    });
    if (!audit || !audit->allocations_tracked)
        return r;
    r.allocations = audit->allocations;
    for (auto &c : clients) {
        if (!c->stats().resimulated_ticks)
            return r;
        r.replayed += c->stats().resimulated_ticks;
    }
    r.passed =
        ok && r.ticks == ticks && r.checks >= 60 && !r.allocations && clients[0]->slot() != clients[1]->slot();
    return r;
}
[[=madi::Suite{"sunna", "rewind at a control reversal reproduces every subsequent tick"}]] void rewind() {
    auto w = create();
    auto ring = reisa::rollback_ring::open({.slots = 2, .bytes_per_slot = 1u << 20});
    madi::REQUIRE!(w&&ring);
    auto step = [&](unsigned t) {
        pad in[]{{int(t / 7 % 3) - 1, 1}, {-1, int(t / 13 % 3) - 1}};
        simulation::step(*w, in, t);
        return reisa::world_hash(*w);
    };
    for (unsigned t = 1; t < 7000; ++t)
        step(t);
    madi::REQUIRE!(ring->save(*w,6999));
    std::vector<reisa::hash128> hashes;
    for (unsigned t = 7000; t <= 10000; ++t)
        hashes.push_back(step(t));
    madi::REQUIRE!(ring->restore(*w,6999));
    for (unsigned t = 7000; t <= 10000; ++t)
        madi::REQUIRE!(hashes[t-7000]==step(t));
}
[[=madi::Suite{"sunna", "two clients replay the same authority over an impaired link"}]] void rollback() {
    auto a = soak(10000), b = soak(10000);
    auto delayed = impaired;
    delayed.latency = sunna::usec{65000};
    delayed.jitter = sunna::usec{12000};
    madi::EXPECT!(soak(1200,delayed).passed);
    for (auto rtt : {60u, 80u, 100u}) {
        auto profile = impaired;
        profile.latency = sunna::usec{rtt * 500ull};
        madi::EXPECT!(soak(1200,profile).passed);
    }
    madi::EXPECT!(soak(1200,{}).passed);
    madi::EXPECT!(a.passed&&b.passed&&a.digest==b.digest&&a.replayed==b.replayed);
}
}
