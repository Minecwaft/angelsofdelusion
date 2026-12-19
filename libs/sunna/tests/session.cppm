export module sunna_tests.session;
import std;
import madi;
import madi.bench;
import sunna;
import sunna_fixture.arena;

namespace sunna_tests::session {
using sunna::usec;
using sunna::tick;

struct [[=sunna::wire{}]] pad {
    std::int8_t dx, dy;
    std::uint8_t fire, reserved;
};
struct world {
    [[=sunna::replicated]] std::array<std::int32_t, 8> x{}, y{};
    [[=sunna::replicated]] std::array<float, 8> heat{};
    [[=sunna::replicated]] std::uint32_t shots = 0;
    std::array<float, 8> render_only{}; // local: never in a snapshot
};
struct demo {
    static constexpr bool replay_elision_safe = true;
    using state = world;
    static constexpr auto disclosure = ::sunna::input_disclosure::shared;
    using input = pad;
    static void step(world &w, std::span<const pad> in, tick t) noexcept {
        for (std::size_t i = 0; i < in.size() && i < 8; ++i) {
            const pad &p = in[i];
            w.x[i] += p.dx;
            w.y[i] += p.dy;
            w.heat[i] = w.heat[i] * 0.97f + (p.fire != 0 ? 1.0f : 0.0f);
            w.shots += p.fire;
        }
        w.x[7] += (t % 7 == 0) ? 1 : 0; // the tick number takes part too
    }
};
using layout = sunna::replicated_layout<world>;
using host_t = sunna::host<sunna::bus_endpoint>;
using server_t = sunna::server_session<demo, host_t>;
using client_t = sunna::client_session<demo, host_t>;

pad script(std::uint32_t player, tick t) noexcept {
    std::uint64_t h = (std::uint64_t{player} << 32 | t / 5) * 0x9E3779B97F4A7C15ull;
    h ^= h >> 29;
    return pad{static_cast<std::int8_t>(int(h & 7) - 3), static_cast<std::int8_t>(int(h >> 3 & 7) - 3),
               static_cast<std::uint8_t>(h >> 6 & 1), 0};
}

sunna::hash128 hash_of(const world &w) {
    std::array<std::byte, layout::bytes> flat{};
    layout::save(w, flat);
    return sunna::state_hash128(flat);
}

constexpr auto fingerprint = sunna::session_fingerprint<demo>();
constexpr sunna::host_config server_config{.fingerprint = fingerprint};
constexpr sunna::host_config client_config = [] {
    sunna::host_config c{.fingerprint = fingerprint};
    c.accept_incoming = false;
    return c;
}();

struct net {
    sunna::memory_bus bus;
    std::optional<host_t> server_host;
    std::vector<host_t> client_hosts;
    std::optional<server_t> server;
    std::vector<client_t> clients;
    std::uint64_t other_events = 0;

    net(std::size_t n, const sunna::link_profile &link, const sunna::session_config &cfg = {})
        : bus(sunna::bus_config{.seed = 42, .link = link}) {
        client_hosts.reserve(n);
        clients.reserve(n);
        server_host.emplace(*bus.attach().and_then([](sunna::bus_endpoint e) { return host_t::open(e, server_config); }));
        server.emplace(*server_t::open(*server_host, cfg));
        for (std::size_t i = 0; i < n; ++i) {
            client_hosts.push_back(*bus.attach().and_then([](sunna::bus_endpoint e) { return host_t::open(e, client_config); }));
            const auto id = client_hosts.back().connect(server_host->endpoint().local_address(), bus.now());
            clients.push_back(*client_t::open(client_hosts.back(), *id, cfg));
        }
    }
    void step(usec dt = usec{1'000}) {
        auto any = [this](const auto &) noexcept { ++other_events; };
        (void)server->update(bus.now(), any);
        for (std::size_t i = 0; i < clients.size(); ++i) {
            auto &c = clients[i];
            c.submit(script(c.slot(), c.current_tick() + 1));
            (void)c.update(bus.now(), any);
        }
        bus.advance(dt);
    }
};

std::vector<sunna::hash128> scenario(std::size_t ticks) {
    net n{2, sunna::link_profile{.loss_ppm = 20'000, .latency = usec{15'000}, .jitter = usec{6'000},
                                 .reorder_ppm = 10'000, .duplicate_ppm = 5'000}};
    std::vector<sunna::hash128> hashes;
    hashes.reserve(ticks);
    world replay{};
    tick seen = 0;
    while (seen < ticks) {
        n.step();
        for (; seen < n.server->current_tick() && seen < ticks; ++seen) {
            const tick t = seen + 1;
            const auto in = n.server->inputs_at(t);
            const auto h = n.server->hash_at(t);
            if (!in || !h) // fell out of the window: cannot happen at 1 ms steps
                return {};
            demo::step(replay, *in, t);
            if (hash_of(replay) != *h)
                return {};
            hashes.push_back(*h);
        }
    }
    for (const auto &c : n.clients)
        if (c.stats().desyncs != 0 || c.stats().snapshots_received < ticks / 2)
            return {};
    return hashes;
}
}

export namespace sunna_tests::session {
[[=madi::Suite{"session", "an initial snapshot leaves room for the first input and baseline acknowledgement"}]]
void bounded_startup() {
    // Even a zero RTT would use all three slots for the default lead plus one.
    for (unsigned window : {3u, 8u}) {
        net n{2, {}, {.history = 128, .cadence = {60, 1}, .retain_debt = true, .prediction_window = window}};
        for (unsigned i = 0; i < 500; ++i) {
            n.step();
            for (const auto &c : n.clients)
                madi::EXPECT!(c.current_tick() - c.server_tick() <= window);
        }
        madi::EXPECT!(n.server->stats().full_snapshots == 2);
        madi::EXPECT!(n.server->stats().inputs_received >= 40);
        for (const auto &c : n.clients)
            madi::EXPECT!(c.server_tick() >= 25 && c.stats().desyncs == 0);
    }
}

[[=madi::Suite{"session", "early presentation clamps and lost first acknowledgement recovers"}]]
void first_ack_loss() {
    net n{1, {}, {.history = 128, .cadence = {60, 1}, .retain_debt = true, .prediction_window = 3}};
    auto &c = n.clients.front();
    for (int i=0; i<100 && !c.ready(); ++i) n.step();
    madi::REQUIRE!(c.ready());
    const auto start = n.bus.now() - usec{1000};
    madi::EXPECT!(c.alpha(start-usec{1}) == 0 && c.alpha(start) == 0);
    madi::EXPECT!(c.alpha(start+usec{8000}) > .45f && c.alpha(start+usec{8000}) < .51f);
    madi::EXPECT!(c.alpha(start+usec{17000}) == 1);
    madi::EXPECT!(n.server->alpha(usec{0}) == 0 && n.server->alpha(start+usec{17000}) == 1);
    madi::REQUIRE!(n.bus.partition(0,1,n.bus.now(),n.bus.now()+usec{80000}));
    for (int i=0; i<70; ++i) n.step();
    madi::EXPECT!(n.server->stats().inputs_received == 0 && c.stats().ticks == 1);
    for (int i=0; i<430; ++i) {
        n.step();
        madi::EXPECT!(c.current_tick()-c.server_tick() <= 3 && c.alpha(usec{0}) == 0);
    }
    madi::EXPECT!(n.server->stats().full_snapshots == 1 && c.server_tick() >= 25);
    madi::EXPECT!(n.server->stats().inputs_received >= 15 && c.stats().desyncs == 0);
}

struct JoinState {
    [[=sunna::replicated]] std::array<unsigned,8192> terrain{};
};
struct JoinGame {
    using state=JoinState;
    using input=pad;
    static constexpr auto disclosure=sunna::input_disclosure::shared;
    static void step(state&,std::span<const input>,tick) noexcept {}
};
[[=madi::Suite{"session","fragmented late join completes over a lossy MemoryBus and switches to deltas"}]]
void late_join() {
    sunna::memory_bus bus(sunna::bus_config{.seed=42,.link={.loss_ppm=50000,.latency=usec{2000},.jitter=usec{500}}});
    sunna::host_config cfg{.max_peers=1,
                           .fingerprint=sunna::session_fingerprint<JoinGame>()};
    auto a=host_t::open(*bus.attach(),cfg);
    cfg.accept_incoming=false;
    auto b=host_t::open(*bus.attach(),cfg);
    madi::REQUIRE!(a && b);
    auto peer=b->connect(a->endpoint().local_address(),bus.now());
    madi::REQUIRE!(peer.has_value());
    sunna::session_config sc{.max_players=1,.history=128};
    auto server=sunna::server_session<JoinGame,host_t>::open(*a,sc);
    auto client=sunna::client_session<JoinGame,host_t>::open(*b,*peer,sc);
    madi::REQUIRE!(server && client);
    for(unsigned i=0;i<8192;++i) server->state().terrain[i]=i*2654435761u;
    auto events=[](const auto&) noexcept {};
    auto altered=false;
    for(unsigned i=0;i<8000 && client->stats().snapshots_received<8;++i) {
        if(!altered && client->stats().snapshots_received>=2) {
            altered=true;
            for(auto& cell:server->state().terrain) cell^=0x7152931u;
        }
        (void)server->update(bus.now(),events);
        client->submit({});
        (void)client->update(bus.now(),events);
        bus.advance(usec{1000});
    }
    madi::EXPECT!(client->stats().snapshots_received>=8 && server->stats().full_snapshots<8);
    madi::EXPECT!(altered && server->stats().full_snapshots>=2 && client->current().terrain==server->state().terrain);
}
[[=madi::Suite{"session", "replicated layout"}]] void replicated_layout() {
    static_assert(layout::fields.size() == 4 && layout::runs.size() == 1);
    static_assert(layout::bytes == 8 * 4 * 3 + 4);
    world w;
    w.x[2] = 5;
    w.heat[7] = 1.5f;
    w.shots = 9;
    w.render_only[0] = 3.0f;
    std::array<std::byte, layout::bytes> flat{};
    layout::save(w, flat);
    world back;
    back.render_only[0] = -1.0f;
    layout::load(back, flat);
    madi::EXPECT!(back.x == w.x && back.heat == w.heat && back.shots == 9u);
    madi::EXPECT!(back.render_only[0] == -1.0f); // not replicated: untouched by a load
    static_assert(sunna::session_fingerprint<demo>() != sunna::protocol_fingerprint);
}

struct [[gnu::explicit_padding]] padded_value {
    std::uint8_t flag{};
    unsigned score{};
};
struct padded_array {
    [[=sunna::replicated]] std::array<padded_value,2> values{};
};
static_assert(sunna::replicated_layout<padded_array>::bytes == 10);

struct sample_base {
    unsigned counter{};
    [[=sunna::local]] unsigned cache{};
};
struct sample : sample_base {
    [[=sunna::baseline_xor{0x3f800000u}]] std::array<float,17> scales{};
};
struct nested_state {
    [[=sunna::replicated]] std::array<sample,2> values{};
    [[=sunna::replicated]] unsigned last{};
};
[[=madi::Suite{"session", "nested arrays skip local base fields and xor all lanes"}]]
void nested_layout() {
    using layout=sunna::replicated_layout<nested_state>;
    static_assert(layout::fields[0].size==144 && layout::fields[1].offset==144);
    nested_state src{},dst{};
    src.values[0].scales.fill(1.f);
    src.values[1].scales.fill(-0.f);
    src.values[1].counter=9;
    dst.values[1].cache=31;
    src.last=7;
    std::array<std::byte,layout::bytes> bytes{};
    layout::save(src,bytes);
    madi::EXPECT!(std::ranges::all_of(std::span(bytes).first(72),[](auto b){return b==std::byte{};}));
    layout::load(dst,bytes);
    madi::EXPECT!(dst.values[1].cache==31 && dst.values[1].counter==9 && dst.last==7);
    madi::EXPECT!(std::memcmp(&dst.values[1].scales,&src.values[1].scales,68)==0);
}

[[=madi::Suite{"session", "config validation"}]] void config() {
    madi::EXPECT_MATCH!(sunna::validate(sunna::session_config{}), {.value});
    madi::EXPECT_MATCH!(sunna::validate(sunna::session_config{.max_players = 65}), {.error: sunna::error::invalid_argument});
    madi::EXPECT_MATCH!(sunna::validate(sunna::session_config{.history = 1}), {.error: sunna::error::invalid_argument});
    madi::EXPECT_MATCH!(sunna::validate(sunna::session_config{.input_channel = 3, .snapshot_channel = 3}),
                        {.error: sunna::error::invalid_argument});
}

[[=madi::Suite{"session", "10,000-tick determinism"}]] void determinism() {
    const auto first = scenario(10'000);
    madi::REQUIRE!(first.size() == 10'000u);
    const auto second = scenario(10'000);
    madi::EXPECT!(second == first);
}

[[=madi::Suite{"session", "reconciles after a partition"}]] void partition() {
    net n{1, sunna::link_profile{.latency = usec{10'000}}, {.prediction_diagnostics = true}};
    for (int i = 0; i < 1'000; ++i)
        n.step();
    madi::REQUIRE!(n.clients[0].ready());
    const auto cut = n.bus.now();
    madi::REQUIRE!(n.bus.partition(0, 1, cut, cut + usec{400'000}).has_value());
    for (int i = 0; i < 400; ++i)
        n.step();
    for (int i = 0; i < 1'500; ++i)
        n.step();
    const auto before = n.clients[0].stats().mispredictions;
    std::uint32_t compared = 0, equal = 0;
    for (int i = 0; i < 2'000; ++i) {
        n.step();
        const tick s = n.clients[0].server_tick();
        const auto server = n.server->hash_at(s);
        const auto predicted = n.clients[0].predicted_hash(s);
        if (server && predicted) {
            ++compared;
            equal += *server == *predicted;
        }
    }
    const auto &st = n.clients[0].stats();
    madi::EXPECT!(n.server->stats().inputs_missing > 0u); // the partition did cost inputs
    madi::EXPECT!(st.desyncs == 0u);
    madi::EXPECT!(st.resimulated_ticks > 0u);
    madi::EXPECT!(st.mispredictions == before); // converged: no new mispredictions
    madi::EXPECT!(compared > 1'000u && equal == compared);
}

// Host & Play: a local player and a remote client giving the same inputs produce the same
// authoritative states on their servers.
[[=madi::Suite{"session", "local player matches a remote client"}]] void local_parity() {
    net remote{1, sunna::link_profile{}};
    net local{0, sunna::link_profile{}};
    auto me = local.server->attach_local_player();
    madi::REQUIRE!(me.has_value());
    madi::EXPECT!(me->slot() == 0u && me->ready());
    // Inputs start after a quiet second, by when the remote client is running ahead of its server.
    auto quiet = [](std::uint32_t, tick t) { return t < 60 ? pad{} : script(0, t); };
    for (int ms = 0; ms < 3'000; ++ms) {
        me->submit(quiet(0, local.server->current_tick() + 1));
        local.step();
        auto &c = remote.clients[0];
        c.submit(quiet(0, c.current_tick() + 1));
        auto any = [](const auto &) noexcept {};
        (void)remote.server->update(remote.bus.now(), any);
        (void)c.update(remote.bus.now(), any);
        remote.bus.advance(usec{1'000});
    }
    const tick last = std::min(local.server->current_tick(), remote.server->current_tick());
    madi::REQUIRE!(last > 150u);
    madi::EXPECT!(local.server->hash_at(last).value_or({}) == remote.server->hash_at(last).value_or({1, 1}));
    madi::EXPECT!(remote.server->stats().inputs_late == 0u);
    madi::EXPECT!(hash_of(me->current()) == local.server->hash_at(local.server->current_tick()).value_or({}));
}

struct WideState {
    [[=sunna::replicated]] std::array<unsigned,24576> cells{}; // 96 KiB: over the default 64 KiB message
};
struct WideGame {
    using state=WideState;
    using input=pad;
    static constexpr auto disclosure=sunna::input_disclosure::shared;
    static void step(state&,std::span<const input>,tick) noexcept {}
};
[[=madi::Suite{"session","host_config_for sizes the peer limits and fingerprint for a session"}]]
void sized_host() {
    const sunna::session_config sc{.max_players=2};
    madi::EXPECT!(!sunna::check_budget<WideGame>(sc,sunna::host_config{}.peer,true));
    auto cfg=sunna::host_config_for<WideGame>(sc,{.max_peers=2});
    madi::REQUIRE!(cfg.has_value());
    madi::EXPECT!(cfg->max_peers==2u && cfg->fingerprint==sunna::session_fingerprint<WideGame>());
    madi::EXPECT!(sunna::check_budget<WideGame>(sc,cfg->peer,true) && sunna::check_budget<WideGame>(sc,cfg->peer,false));
    madi::EXPECT!(cfg->peer.max_message_bytes>=sunna::budget_for<WideGame>(sc).message_bytes());
    auto pooled=sunna::host_config_for<WideGame>(sc,{.max_peers=2,.pool=sunna::transport_pool_config{
        .tx_frames=64,.unreliable_bytes=4096,.reserved_control_frames=16,.per_peer_frame_limit=8}});
    madi::REQUIRE!(pooled.has_value());
    const auto &pool=*pooled->pool;
    const auto frames=sunna::plan_frames(sunna::proto::delivery::reliable_unordered,
                                         sunna::budget_for<WideGame>(sc).snapshot_bytes).count;
    madi::EXPECT!(pool.per_peer_frame_limit>=frames && pool.per_peer_frame_limit>8u &&
                  pool.tx_frames-pool.reserved_control_frames>=pool.per_peer_frame_limit &&
                  pool.unreliable_bytes>=pooled->peer.unreliable_queue_bytes);
    using wide_host=sunna::host<sunna::null_endpoint>;
    auto host=wide_host::open(sunna::null_endpoint{},*pooled);
    madi::REQUIRE!(host.has_value());
    madi::EXPECT!(sunna::server_session<WideGame,wide_host>::open(*host,sc).has_value());
    auto small=sunna::host_config_for<demo>({});
    madi::REQUIRE!(small.has_value());
    madi::EXPECT!(small->peer.max_message_bytes==sunna::peer_config{}.max_message_bytes && small->fingerprint==fingerprint);
}

[[=madi::Suite{"session","single-player on null_endpoint matches Host & Play over the bus"}]]
void single_player() {
    using solo_host=sunna::host<sunna::null_endpoint>;
    constexpr auto offline=sunna::offline_host_config<demo>({});
    static_assert(offline.has_value() && offline->max_peers==1 && !offline->accept_incoming && offline->fingerprint==fingerprint);
    auto host=solo_host::open(sunna::null_endpoint{},*offline);
    madi::REQUIRE!(host.has_value());
    auto solo=sunna::server_session<demo,solo_host>::open(*host);
    madi::REQUIRE!(solo.has_value());
    auto me=solo->attach_local_player();
    net local{0,sunna::link_profile{}};
    auto them=local.server->attach_local_player();
    madi::REQUIRE!(me && them);
    usec now{0};
    auto any=[](const auto&) noexcept {};
    for(int ms=0;ms<2'000;++ms) {
        me->submit(script(0,solo->current_tick()+1));
        them->submit(script(0,local.server->current_tick()+1));
        (void)solo->update(now,any);
        local.step();
        now+=usec{1'000};
    }
    const tick last=std::min(solo->current_tick(),local.server->current_tick());
    madi::REQUIRE!(last>100u);
    madi::EXPECT!(solo->hash_at(last).value_or({})==local.server->hash_at(last).value_or({1,1}));
}

[[=madi::Suite{"session", "a full server refuses players"}]] void full() {
    net n{2, sunna::link_profile{}, sunna::session_config{.max_players = 1}};
    for (int i = 0; i < 300; ++i)
        n.step();
    madi::EXPECT!(n.server->players() == 1u);
    madi::EXPECT!(n.server->stats().refused_players == 1u);
    madi::EXPECT!(n.clients[0].ready() != n.clients[1].ready());
    madi::EXPECT_MATCH!(n.server->attach_local_player(), {.error: sunna::error::server_full});
}

// Fail after modifying the staged image, on the second replayed step.
struct fallible {
    using state = world;
    static constexpr auto disclosure = ::sunna::input_disclosure::shared;
    using input = pad;
    static sunna::result<void> step(state &w, std::span<const pad>, tick t) noexcept {
        w.shots = t;
        if (t == 3) return std::unexpected(sunna::error::capacity_exhausted);
        return {};
    }
};
[[=madi::Suite{"session", "a failed replay publishes neither intermediate hashes nor partial state"}]]
void aborted_replay() {
    sunna::memory_bus bus;
    auto authority = host_t::open(*bus.attach(), server_config);
    static_assert(sunna::session_fingerprint<fallible>()==fingerprint);
    auto remote = host_t::open(*bus.attach(), client_config);
    madi::REQUIRE!(authority && remote);
    auto id = remote->connect(authority->endpoint().local_address(), bus.now());
    madi::REQUIRE!(id.has_value());
    auto server = sunna::server_session<fallible, host_t>::open(*authority);
    auto client = sunna::client_session<fallible, host_t>::open(*remote, *id);
    madi::REQUIRE!(server && client);
    // Assign the incoming connection a nonzero slot. A failed initial
    // correction must leave the published local slot unchanged.
    auto local = server->attach_local_player();
    madi::REQUIRE!(local.has_value());
    auto ignore = [](const auto &) noexcept {};
    for (int ms = 0; ms < 100; ++ms) {
        server->update(bus.now(), ignore);
        client->update(bus.now(), ignore);
        bus.advance(usec{1000});
    }
    madi::EXPECT_MATCH!(client->status(), {.error: sunna::error::capacity_exhausted});
    madi::EXPECT!(client->stats().snapshots_received == 1 && client->server_tick() == 0);
    madi::EXPECT!(client->current_tick() == 0 && !client->ready() && client->slot() == 0);
    madi::EXPECT!(client->current().shots == 0 && client->previous().shots == 0);
    madi::EXPECT!(!client->predicted_hash(1) && !client->predicted_hash(2) && !client->predicted_hash(3));
    madi::EXPECT_MATCH!(server->status(), {.error: sunna::error::capacity_exhausted});
    madi::EXPECT!(server->current_tick() == 2 && server->state().shots == 2 && server->previous().shots == 1);
    madi::EXPECT!(server->hash_at(2) && !server->hash_at(3));
}

[[=madi::Suite{"session", "a snapshot must fit a message"}]] void too_large() {
    sunna::memory_bus bus;
    auto host = bus.attach().and_then([](sunna::bus_endpoint e) {
        return host_t::open(e, sunna::host_config{.peer = {.max_message_bytes = 64}});
    });
    madi::REQUIRE!(host.has_value());
    madi::EXPECT_MATCH!(server_t::open(*host), {.error: sunna::error::message_too_large});
    madi::EXPECT_MATCH!(client_t::open(*host, {}), {.error: sunna::error::message_too_large});
}

[[=madi::Suite{"session", "exact per-peer limits include fragments and catch-up"}]] void sizing() {
    constexpr sunna::session_config c{.history = 1024, .snapshot_interval = 3, .input_redundancy = 1024};
    constexpr auto b = sunna::budget_for<demo>(c);
    static_assert(b.input_bytes > b.snapshot_bytes && b.client_queue_bytes > c.max_catch_up * b.input_bytes);
    static_assert(b.server_queue_bytes == 3 * sunna::plan_frames(sunna::proto::delivery::sequenced, b.snapshot_bytes).queue_bytes);
    sunna::peer_config p{.max_message_bytes = b.message_bytes(), .unreliable_queue_bytes = b.queue_bytes()};
    madi::EXPECT!(sunna::check_budget<demo>(c, p, false).has_value());
    --p.unreliable_queue_bytes;
    madi::EXPECT_MATCH!(sunna::check_budget<demo>(c, p, false), {.error: sunna::error::capacity_exhausted});
    --p.max_message_bytes;
    madi::EXPECT_MATCH!(sunna::check_budget<demo>(c, p, true), {.error: sunna::error::message_too_large});
    p = {};
    p.channels = 15;
    madi::EXPECT_MATCH!(sunna::check_budget<demo>(c, p, false), {.error: sunna::error::invalid_argument});
}

template<bool Racing> void compare_corrections() {
    using enum sunna::reconciliation;
    using fixture = arena::run<Racing>;
    fixture a(replay), b(exact);
    bool equal=true;
    auto check=madi::bench::count([&] {
        for (int t=0;t<10010;++t) {
            a.advance(); b.advance();
            equal &= a.sim->state()==b.sim->state();
            for(unsigned i=0;i<2;++i) {
                auto& ref=*a.players[i];
                auto& candidate=*b.players[i];
                equal &= ref.current()==candidate.current() && ref.previous()==candidate.previous() &&
                         ref.current_tick()==candidate.current_tick() && ref.server_tick()==candidate.server_tick();
            }
        }
    });
    madi::EXPECT!(check && check->allocations_tracked && !check->allocations);
    madi::EXPECT!(equal && a.sim->current_tick()>=10000 && a.sim->state().score[0]>0);
    madi::EXPECT!(!a.sim->stats().state_hash_calls && !a.players[0]->stats().state_hash_calls);
    madi::EXPECT!(!b.players[0]->stats().state_hash_calls);
    madi::EXPECT!(b.players[0]->stats().skipped_ticks>0 && b.players[0]->stats().resimulated_ticks>0);
}
[[=madi::Suite{"session","racing corrections match replay for 10000 ticks"}]]
void laps() { compare_corrections<true>(); }
[[=madi::Suite{"session","simultaneous attacks and guard match replay for 10000 ticks"}]]
void trades() { compare_corrections<false>(); }
[[=madi::Suite{"session","verification is negotiated and comparison memory is explicit"}]]
void verification() {
    using plain=arena::game<true>;
    using verified=arena::game<true,true>;
    static_assert(sunna::session_fingerprint<plain>() != sunna::session_fingerprint<verified>());
    static_assert(sunna::budget_for<verified>().snapshot_bytes == sunna::budget_for<plain>().snapshot_bytes+16);
    sunna::session_config cfg{.correction=sunna::reconciliation::exact};
    madi::EXPECT_MATCH!(sunna::check_budget<plain>(cfg,{},false), {.error: sunna::error::capacity_exhausted});
    arena::run<true,true> n(sunna::reconciliation::replay);
    for(int t=0;t<500;++t) n.advance();
    madi::EXPECT!(n.sim->stats().state_hash_calls>0 && n.players[0]->stats().snapshots_received>400);
    madi::EXPECT!(!n.players[0]->stats().desyncs);
}

[[=madi::Suite{"session", "60 ticks without allocation"}]] void zero_alloc() {
    net n{1, sunna::link_profile{.latency = usec{5'000}}};
    for (int i = 0; i < 2'000; ++i)
        n.step();
    madi::REQUIRE!(n.clients[0].ready());
    const tick start = n.server->current_tick();
    auto measured = madi::bench::count([&] {
        while (n.server->current_tick() < start + 60)
            n.step();
    });
    madi::REQUIRE!(measured.has_value());
    madi::EXPECT!(measured->allocations_tracked);
    madi::EXPECT!(measured->allocations == 0u);
    madi::EXPECT!(n.server->stats().snapshots_sent > 60u);
}
}

export namespace sunna_tests::session {
[[=madi::Suite{"session","rational deadlines retain catch-up debt without drift"}]]
void cadence() {
    sunna::session_config c{.max_players=1,.cadence={60,1},.retain_debt=true};
    using solo=sunna::host<sunna::null_endpoint>;
    auto cfg=sunna::offline_host_config<demo>(c);
    madi::REQUIRE!(cfg);
    auto h=solo::open(sunna::null_endpoint{},*cfg);
    madi::REQUIRE!(h);
    auto s=sunna::server_session<demo,solo>::open(*h,c);
    madi::REQUIRE!(s&&s->attach_local_player());
    unsigned n=0;
    bool valid=true;
    auto update=[&](usec now) {
        return s->update_with_inputs(now,[](const auto&) noexcept {},[&](unsigned,tick t,usec at) noexcept {
            valid &= at.count()==std::int64_t(t)*1000000/60;
            ++n;
            return pad{};
        });
    };
    update(usec{0});
    for(unsigned i=0;i<4500;++i)
        madi::REQUIRE!(update(usec{600000000})==8);
    madi::EXPECT!(valid&&n==36000&&s->alpha(usec{600000000})==0);
    c.cadence.denominator=0;
    madi::EXPECT!(!sunna::validate(c));
}
}
