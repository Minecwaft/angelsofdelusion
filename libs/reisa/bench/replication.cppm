export module reisa_bench.replication;
import std;
import hoshino;
import madi.bench;
import reisa;
import reisa.sunna;
import sunna;

export namespace reisa_bench {
struct [[=reisa::replicated{}]] RTransform {
    float x, y, z;
};
struct [[=reisa::replicated{}]] RVelocity {
    float x, y, z;
};
inline constexpr std::uint32_t replicated_count = 4'096;
using replicated_world = reisa::world<reisa::schema<RTransform, RVelocity, reisa::capacity<replicated_count>>>;
struct [[=sunna::wire{}]] replicated_pad {
    std::int8_t dx, dy;
    std::uint8_t fire, reserved;
};
struct replicated_sim {
    static constexpr auto disclosure = ::sunna::input_disclosure::shared;
    using input = replicated_pad;
    static void step(replicated_world &w, std::span<const replicated_pad>, sunna::tick) noexcept {
        w.query<reisa::write<RTransform>, reisa::read<RVelocity>>().each([](RTransform &t, const RVelocity &v) {
            t.x += v.x * 0.016f;
            t.y += v.y * 0.016f;
            t.z += v.z * 0.016f;
        });
    }
};
using replicated_game = reisa::replicated_game<replicated_world, replicated_sim>;

struct replication_fixture {
    replicated_world w = std::move(*replicated_world::open({.max_tables = 4}));
    replicated_game::state current{}, older{};
    std::array<replicated_pad, 2> inputs{};
    replication_fixture() {
        for (std::uint32_t i = 0; i < replicated_count; ++i) {
            const float f = static_cast<float>(i) * 0.01f;
            (void)w.spawn(RTransform{f, f, f}, RVelocity{1.0f, 2.0f, 3.0f});
        }
        current = *replicated_game::bind(w);
        older = current;
    }
};

[[=madi::bench::Benchmark{"replicated_step", "reisa_world"}, =madi::bench::throughput{.items = replicated_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void replicated_world_step(replication_fixture &f) noexcept { replicated_sim::step(f.w, f.inputs, 1); }

[[=madi::bench::Benchmark{"replicated_step", "reisa_sunna_copy"}, =madi::bench::throughput{.items = replicated_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void replicated_copy_step(replication_fixture &f) noexcept { if (!replicated_game::step(f.current, f.inputs, 1)) std::terminate(); }

[[=madi::bench::Benchmark{"rollback_8tick_resim", "reisa_sunna_copy"}, =madi::bench::throughput{.items = replicated_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void replicated_resim(replication_fixture &f) noexcept {
    f.current = f.older;
    for (sunna::tick t = 1; t <= 8; ++t)
        if (!replicated_game::step(f.current, f.inputs, t)) std::terminate();
    madi::bench::do_not_optimize!(f.current.entity_meta[1]);
}
// Staged replay with only the two presentation images observable.
// Both paths operate on a private world. Neither publishes intermediate steps.
inline int staged_replay() {
    using layout=sunna::replicated_layout<replicated_game::state>;
    struct fixture : replication_fixture { replicated_game::state prior; };
    auto a=std::make_unique<fixture>(), b=std::make_unique<fixture>();
    std::vector<std::byte> first(layout::bytes), second(layout::bytes);
    auto equal=[&](const auto& x,const auto& y) {
        layout::save(x,first);
        layout::save(y,second);
        return first==second;
    };
    std::println("depth,copy_ns,staged_ns,ratio,low,high,copy_p95,staged_p95,copy_p99,staged_p99,copy_max,staged_max,allocations,cycles,switches");
    auto scratch=std::move(*replicated_world::open({.max_tables=4}));
    replicated_game::staged_replay policy{scratch};
    for (unsigned depth:{0,1,4,8,16,32}) {
        bool ok=true;
        auto copy=[&] {
            a->current=a->prior=a->older;
            if(!depth && !replicated_game::restore(a->current,0)) {ok=false;return;}
            for(unsigned t=1;t<=depth;++t) {
                a->prior=a->current;
                if(!replicated_game::step(a->current,a->inputs,t)) { ok=false; return; }
            }
            madi::bench::do_not_optimize!(&a->current);
            madi::bench::do_not_optimize!(&a->prior);
        };
        auto staged=[&] {
            auto *active=b->current.world;
            b->current=b->prior=b->older;
            b->current.world=b->prior.world=active;
            ok &= policy.run(b->current,b->prior,0,depth,[&](sunna::tick) noexcept {
                return std::span<const replicated_pad>{b->inputs};
            }).has_value();
            madi::bench::do_not_optimize!(&b->current);
            madi::bench::do_not_optimize!(&b->prior);
        };
        // Materialize the scratch archetypes before auditing steady-state work.
        copy(); staged();
        auto audit=madi::bench::count([&]{ copy(); staged(); });
        if(!audit || !audit->allocations_tracked || audit->allocations || !ok ||
           !equal(a->current,b->current) || !equal(a->prior,b->prior)) {
            std::println("replay depth {} ok {} allocations {} current {} prior {}",depth,ok,
                         audit?audit->allocations:999,equal(a->current,b->current),equal(a->prior,b->prior));
            return 1;
        }
        auto pair=madi::bench::measure_pair(copy,staged,
            madi::bench::adaptive{.epochs=31,.min_time=std::chrono::microseconds(500),
                               .max_time=std::chrono::seconds(30),.resamples=4096});
        if(!ok || !pair || pair->subject.epochs!=31 || !(pair->ratio_ci_low>0)) return 1;
        std::println("{},{},{},{},{},{},{},{},{},{},{},{},{},{},{}",depth,pair->baseline.ns_per_op,pair->subject.ns_per_op,
                     pair->ratio,pair->ratio_ci_low,pair->ratio_ci_high,
                     pair->baseline.p95_ns,pair->subject.p95_ns,pair->baseline.max_ns,pair->subject.max_ns,
                     pair->baseline.max_ns,pair->subject.max_ns,audit->allocations,audit->thread_cycles,
                     audit->context_switches);
    }
    return 0;
}

// Direct in-memory delivery isolates whole-session work from socket service.
struct session_pipe {
    sunna::host_config cfg{};
    bool join{};
    std::vector<std::byte> buffer;
    std::size_t used{};
    unsigned char channel{};
    session_pipe *other{};
    const auto &config() const noexcept { return cfg; }
    sunna::result<sunna::peer_stats> stats(sunna::peer_id) const noexcept { return sunna::peer_stats{}; }
    sunna::result<void> flush(sunna::usec) noexcept {return {};}
    sunna::result<void> disconnect(sunna::peer_id,unsigned) noexcept {return {};}
    sunna::result<void> send(sunna::peer_id,unsigned char ch,sunna::proto::delivery,sunna::priority,
                             std::span<const std::byte> bytes) noexcept {
        if(other->used || bytes.size()>other->buffer.size()) return std::unexpected(sunna::error::backpressure);
        std::memcpy(other->buffer.data(),bytes.data(),bytes.size());
        other->used=bytes.size();
        other->channel=ch;
        return {};
    }
    void service(sunna::usec,auto visit) noexcept {
        if(std::exchange(join,false))
            visit(sunna::host_event{sunna::connected_event{{0,1},{},true}});
        if(auto n=std::exchange(used,0))
            visit(sunna::host_event{sunna::message_event{{0,1},channel,sunna::proto::delivery::sequenced,
                                                        {buffer.data(),n}}});
    }
};
template<bool Staged> struct correction_pair {
    using policy=std::conditional_t<Staged,replicated_game::staged_replay,std::monostate>;
    using authority=sunna::server_session<replicated_game,session_pipe>;
    using predictor=sunna::client_session<replicated_game,session_pipe,policy>;
    replication_fixture origin,live;
    replicated_world scratch=std::move(*replicated_world::open({.max_tables=4}));
    session_pipe upstream,downstream;
    std::optional<authority> server;
    std::optional<predictor> client;
    sunna::usec time{};
    unsigned depth;
    bool ok=true;
    explicit correction_pair(unsigned d):depth(d) {
        sunna::session_config cfg{.max_players=2,.history=64,.input_lead=d,.max_catch_up=1};
        auto budget=sunna::budget_for<replicated_game>(cfg);
        upstream.other=&downstream;
        downstream.other=&upstream;
        upstream.join=true;
        for(auto *pipe:{&upstream,&downstream}) {
            pipe->cfg.fingerprint=sunna::session_fingerprint<replicated_game>();
            pipe->cfg.peer.max_message_bytes=budget.message_bytes();
            pipe->cfg.peer.unreliable_queue_bytes=budget.queue_bytes();
            pipe->buffer.resize(budget.message_bytes());
        }
        auto host=authority::open(upstream,cfg,origin.older);
        auto remote=predictor::open(downstream,{0,1},cfg,live.older,[&]() -> policy {
            if constexpr(Staged) return {scratch};
            else return {};
        }());
        if(!host || !remote) { ok=false;return; }
        server.emplace(std::move(*host));
        client.emplace(std::move(*remote));
        server->update(time,[](const auto &) noexcept {});
    }
    void advance() noexcept {
        if(!ok) return;
        auto ignore=[](const auto &) noexcept {};
        time+=sunna::usec{16667};
        auto before=client->stats().resimulated_ticks;
        bool first=!client->ready();
        server->update(time,ignore);
        client->update(time,ignore);
        ok=server->status() && client->ready() && client->server_tick()==server->current_tick()
            && client->stats().resimulated_ticks-before==depth+unsigned(first)
            && !server->stats().send_errors && !client->stats().send_errors;
    }
};
inline int session_replay() {
    using layout=sunna::replicated_layout<replicated_game::state>;
    std::vector<std::byte> left(layout::bytes),right(layout::bytes);
    auto equal=[&](const auto &a,const auto &b) {
        layout::save(a,left);
        layout::save(b,right);
        return left==right;
    };
    std::println("depth,workers,copy_ns,staged_ns,ratio,low,high,scratch_table_bytes,copy_p95,staged_p95,copy_p99,staged_p99,copy_max,staged_max,allocations,cycles,switches");
    for(unsigned workers:{0,1}) {
        auto background=std::make_unique<replication_fixture>();
        std::jthread worker;
        if(workers) worker=std::jthread([&](std::stop_token stop) {
            while(!stop.stop_requested()) {
                replicated_sim::step(background->w,background->inputs,1);
                madi::bench::do_not_optimize!(&background->w);
            }
        });
        for(unsigned depth:{0,1,4,8,16,32}) {
            auto a=std::make_unique<correction_pair<false>>(depth);
            auto b=std::make_unique<correction_pair<true>>(depth);
            auto copy=[&]{a->advance();};
            auto staged=[&]{b->advance();};
            for(unsigned i=0;i<64;++i) {
                copy(); staged();
                if(!a->ok || !b->ok || !equal(a->client->current(),b->client->current())
                    || !equal(a->client->previous(),b->client->previous())) return 1;
            }
            auto audit=madi::bench::count([&]{copy();staged();});
            if(!audit || !audit->allocations_tracked || audit->allocations) return 1;
            auto pair=madi::bench::measure_pair(copy,staged,madi::bench::adaptive{.epochs=31,
                .min_time=std::chrono::microseconds(500),.max_time=std::chrono::seconds(30),.resamples=4096});
            if(!a->ok || !b->ok || !pair || pair->subject.epochs!=31 || !(pair->ratio_ci_low>0)) return 1;
            std::println("{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{}",depth,workers,pair->baseline.ns_per_op,
                         pair->subject.ns_per_op,pair->ratio,pair->ratio_ci_low,pair->ratio_ci_high,
                         b->scratch.stats().table_bytes,
                     pair->baseline.p95_ns,pair->subject.p95_ns,pair->baseline.max_ns,pair->subject.max_ns,
                     pair->baseline.max_ns,pair->subject.max_ns,audit->allocations,audit->thread_cycles,
                     audit->context_switches);
        }
    }
    return 0;
}
// Time the real bridge at fixed schema widths and varying live counts.
template <unsigned N> struct replica_case {
    using World = reisa::world<reisa::schema<RTransform, RVelocity, reisa::capacity<N>>>;
    struct sim {
        static constexpr auto disclosure = ::sunna::input_disclosure::shared;
        using input = replicated_pad;
        static void step(World &w, std::span<const input>, sunna::tick) noexcept {
            w.template query<reisa::write<RTransform>, reisa::read<RVelocity>>().each(
                [](RTransform &p, const RVelocity &v) { p.x += v.x; p.y += v.y; p.z += v.z; });
        }
    };
    using game = reisa::replicated_game<World, sim>;
    using layout = sunna::replicated_layout<typename game::state>;
    World w = std::move(*World::open({.max_tables = 4}));
    typename game::state image{};
    explicit replica_case(unsigned pct) {
        for (unsigned i = 0; i < N * pct / 100; ++i)
            if (!w.spawn(RTransform{float(i), 0, 0}, RVelocity{1, 2, 3})) std::terminate();
        image = *game::bind(w);
    }
    void run() noexcept {
        if (!game::step(image, {}, 1)) std::terminate();
        madi::bench::do_not_optimize!(image.entity_meta.data());
    }
};
template <unsigned N> void replicate(unsigned pct) {
    static auto low = std::make_unique<replica_case<N>>(10);
    static auto full = std::make_unique<replica_case<N>>(100);
    (pct == 10 ? low : full)->run();
}
inline constexpr auto live = madi::bench::cases{std::array{std::tuple{10u}, std::tuple{100u}}};
[[=madi::bench::Benchmark{"scale", "replica_256"}, =live]]
void replica_small(unsigned pct) { replicate<256>(pct); }
[[=madi::bench::Benchmark{"scale", "replica_4096"}, =live]]
void replica_large(unsigned pct) { replicate<4096>(pct); }

template <unsigned N> bool check_replica() {
    using F = replica_case<N>;
    constexpr auto budget = sunna::budget_for<typename F::game>();
    for (unsigned pct : {10u, 100u}) {
        auto f = std::make_unique<F>(pct);
        std::vector<std::byte> prev(budget.state_bytes), next(budget.state_bytes), delta(budget.snapshot_bytes);
        F::layout::save(f->image, prev);
        auto audit = madi::bench::count([&] { f->run(); });
        if (!audit || audit->allocations) return false;
        F::layout::save(f->image, next);
        auto size = hoshino::delta::sparse_encode(prev, next, delta);
        if (!size) return false;
        std::println("Reisa {} slots {}% live, image {} B, first movement delta {} B, message max {} B, queue {} B",
                     N, pct, budget.state_bytes, *size, budget.message_bytes(), budget.server_queue_bytes);
    }
    return true;
}
inline int replica_footprint() {
    if (!check_replica<256>() || !check_replica<4096>()) return 1;
    std::println("Steady-state allocations in replica copy audits, 0");
    return 0;
}
}
