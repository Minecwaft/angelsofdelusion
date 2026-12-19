export module reisa_tests.schedule;
import std;
import madi;
import madi.bench;
import reisa;
import hoshino;

namespace reisa_tests::schedule_detail {
struct Position {
    float x, y, z;
};
struct Velocity {
    float x, y, z;
};
struct [[=reisa::sparse_set{}]] Health {
    std::int32_t hp;
};
struct [[=reisa::resource{}]] Clock {
    std::uint32_t frame;
    float dt;
};
struct Dead {};

using World = reisa::world<reisa::schema<Position, Velocity, Health, Clock, Dead>>;

void integrate(reisa::query<World, reisa::write<Position>, reisa::read<Velocity>> q, const Clock &clock) {
    const float dt = clock.dt;
    q.each_chunk([dt](auto p, auto v, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) {
            p.x[i] += v.x[i] * dt;
            p.y[i] += v.y[i] * dt;
        }
    });
}
void damp(reisa::query<World, reisa::write<Velocity>> q) {
    q.each_chunk([](auto v, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i)
            v.x[i] *= 0.5f;
    });
}
void observe(reisa::query<World, reisa::read<Position>> q) {
    q.each_chunk([](auto p, std::size_t n) {
        float s = 0;
        for (std::size_t i = 0; i < n; ++i)
            s += p.x[i];
        (void)s;
    });
}
void tick(Clock &clock) {
    ++clock.frame;
}
void cull(reisa::query<World, reisa::read<Position>, reisa::read<Health>> q, reisa::command_buffer<World> &cmds) {
    q.each([&](reisa::entity e, const Position &p, const Health &h) {
        if (h.hp <= 0 || p.x > 1000.0f)
            (void)cmds.destroy(e);
    });
}
void hurt(reisa::query<World, reisa::write<Health>> q) {
    q.each([](Health &h) { h.hp -= 1; });
}
void parallel_integrate(reisa::query<World, reisa::write<Position>, reisa::read<Velocity>> q, hoshino::executor &ex) {
    q.par_each_chunk(ex, [](auto p, auto v, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i)
            p.x[i] += v.x[i];
    });
}
void add_rows(reisa::query<World,reisa::read<Position>> q,hoshino::executor& ex,reisa::command_set<World>& cmds) {
    q.par_each_chunk(ex,cmds,[](auto& buf,auto p,std::size_t n){
        if(n) (void)buf.spawn(Position{p.x[0],0,0});
    });
}
void everything(World &w) { (void)w.size(); }

// An emitted memory dependency can explain a schedule edge. The access
// terms still order resources, zero-work queries and change tracking.
consteval bool conflict_on(std::meta::info a,std::meta::info b,std::meta::info component) {
    using namespace std::meta;
    for (auto w : conflict_witnesses(effects_of(a),effects_of(b)))
        if (w.first.root==root_kind::region && w.second.root==root_kind::region &&
            w.first.entity==component && w.second.entity==component) return true;
    return false;
}
static_assert(conflict_on(^^integrate,^^damp,^^Velocity));
static_assert(!conflict_on(^^integrate,^^damp,^^Position));
static_assert(!conflict_on(^^integrate,^^hurt,^^Health));

using Tick = reisa::schedule<World, ^^integrate, ^^damp, ^^observe, ^^tick, ^^cull, ^^hurt>;
using Exclusive = reisa::schedule<World, ^^observe, ^^everything, ^^observe>;

inline World filled(std::uint32_t n) {
    auto w = std::move(*World::open({.capacity = 1u << 18, .max_tables = 16}));
    for (std::uint32_t i = 0; i < n; ++i) {
        auto e = *w.spawn(Position{static_cast<float>(i % 1500), 0, 0}, Velocity{1.0f, 2.0f, 0});
        (void)w.insert(e, Health{static_cast<std::int32_t>(i % 5)});
    }
    w.resource<Clock>() = {0, 0.5f};
    return w;
}

inline std::uint64_t hash(World &w) {
    std::uint64_t h = 0xcbf29ce484222325ULL;
    w.query<reisa::read<Position>, reisa::read<Velocity>>().each([&](reisa::entity e, const Position &p, const Velocity &v) {
        h = (h ^ e.bits) * 0x100000001b3ULL;
        h = (h ^ std::bit_cast<std::uint32_t>(p.x)) * 0x100000001b3ULL;
        h = (h ^ std::bit_cast<std::uint32_t>(p.y)) * 0x100000001b3ULL;
        h = (h ^ std::bit_cast<std::uint32_t>(v.x)) * 0x100000001b3ULL;
    });
    return h ^ w.size();
}

inline std::uint64_t run_frames(std::uint32_t workers) {
    auto w = filled(20000);
    auto ex = std::move(*hoshino::executor::open({.workers = workers}));
    auto cmds = std::move(*reisa::command_set<World>::open({.workers = Tick::widest}));
    for (int f = 0; f < 8; ++f)
        if (!Tick::run(w, *ex, cmds))
            return 0;
    return hash(w) ^ w.resource<Clock>().frame;
}
// Advice: Sleeping is a bitset tag only ever filtered on; Score is stored to and never loaded.
struct Pos {
    float x;
};
struct Vel {
    float x;
};
struct Score {
    float v;
};
struct Sleeping {};
using AdviceWorld = reisa::world<reisa::schema<Pos, Vel, Score, Sleeping>>;
void advance_awake(reisa::query<AdviceWorld, reisa::write<Pos>, reisa::read<Vel>, reisa::without<Sleeping>> q) {
    q.each_chunk([](auto p, auto v, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i)
            p.x[i] += v.x[i];
    });
}
void reset_score(reisa::query<AdviceWorld, reisa::write<Score>> q) {
    q.each_chunk([](auto s, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i)
            s.v[i] = 1.0f;
    });
}
void whole_world(AdviceWorld &) {}
using Advised = reisa::schedule<AdviceWorld, ^^advance_awake, ^^reset_score>;
using AdvisedExclusive = reisa::schedule<AdviceWorld, ^^advance_awake, ^^reset_score, ^^whole_world>;

struct Dozing {};                     // filtered on by a listed system: inferred fragmenting
struct Awake {};                        // named by no listed system: stays a bitset tag
struct Burst { float energy, decay; };  // named by no listed system: inferred sparse_set
struct [[=reisa::aos{}]] Pinned { float v; }; // likewise, but a layout annotation keeps it in the table
template <class W> void drift(reisa::query<W, reisa::write<Position>, reisa::read<Velocity>, reisa::without<Dozing>> q) {
    q.each_chunk([](auto p, auto v, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i)
            p.x[i] += v.x[i];
    });
}
template <class W> void settle(reisa::query<W, reisa::write<Velocity>> q, reisa::command_buffer<W> &) {
    q.each_chunk([](auto v, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i)
            v.y[i] = 0;
    });
}
using Listed = reisa::world<reisa::schema<Position, Velocity, Dozing, Awake, Burst, Pinned, reisa::systems<^^drift, ^^settle>>>;
template <class W> void takes_world(W &) {}
using TakesWorld = reisa::world<reisa::schema<Position, Burst, reisa::systems<^^takes_world>>>;

// The 10,000-tick proof: a churning world under a schedule with commands and
// par_each_chunk gives the same XXH3-128 hashes on 1, 4 and 8 workers.
void proof_integrate(reisa::query<World, reisa::write<Position>, reisa::read<Velocity>> q, hoshino::executor &ex) {
    q.par_each_chunk(ex, [](auto p, auto v, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) {
            p.x[i] += v.x[i] * 0.5f;
            p.y[i] += v.y[i] * 0.25f;
        }
    });
}
void proof_hurt(reisa::query<World, reisa::write<Health>> q, const Clock &clock) {
    if (clock.frame % 4 == 0)
        q.each([](Health &h) { h.hp -= 1; });
}
void proof_cull(reisa::query<World, reisa::read<Position>, reisa::read<Health>> q, reisa::command_buffer<World> &cmds) {
    q.each([&](reisa::entity e, const Position &p, const Health &h) {
        if (h.hp <= 0 || p.x > 1000.0f)
            (void)cmds.destroy(e);
    });
}
void proof_respawn(const Clock &clock, reisa::command_buffer<World> &cmds) {
    const std::uint32_t n = 20 + clock.frame % 7;
    for (std::uint32_t k = 0; k < n; ++k) {
        const float f = static_cast<float>((clock.frame * 31 + k * 17) % 900);
        if (auto e = cmds.spawn(Position{f, 0, 0}, Velocity{1.0f + static_cast<float>(k % 3), 0.5f, 0}))
            (void)cmds.insert(*e, Health{static_cast<std::int32_t>(1 + (clock.frame + k) % 6)});
    }
}
void proof_tick(Clock &clock) { ++clock.frame; }
using Proof = reisa::schedule<World, ^^proof_integrate, ^^proof_hurt, ^^proof_cull, ^^proof_respawn, ^^proof_tick>;

struct proof_result {
    reisa::hash128 sampled{};
    reisa::hash128 last{};
    std::uint32_t live = 0;
    bool ok = true;
};
inline proof_result run_proof(std::uint32_t workers) {
    proof_result r;
    auto w = filled(2'000);
    auto ex = std::move(*hoshino::executor::open({.workers = workers}));
    auto cmds = std::move(*reisa::command_set<World>::open({.workers = Proof::widest}));
    for (std::uint32_t t = 0; t < 10'000; ++t) {
        r.ok &= Proof::run(w, *ex, cmds).has_value();
        if (t % 97 == 0) {
            const auto h = reisa::world_hash(w, t);
            r.sampled.lo = (r.sampled.lo ^ h.lo) * 0x100000001b3ULL;
            r.sampled.hi = (r.sampled.hi ^ h.hi) * 0x100000001b3ULL;
        }
    }
    r.last = reisa::world_hash(w, 1);
    r.live = w.size();
    return r;
}
}

export namespace reisa_tests::schedule {
using namespace reisa_tests::schedule_detail;

[[=madi::Suite{"schedule", "waves from declared access"}]] constexpr void waves() {
    static_assert(Tick::wave[0] == 0); // integrate
    static_assert(Tick::wave[1] == 1); // damp: integrate reads Velocity
    static_assert(Tick::wave[2] == 1); // observe: integrate writes Position
    static_assert(Tick::wave[3] == 1); // tick: integrate reads Clock
    static_assert(Tick::wave[4] == 1); // cull: integrate writes Position
    static_assert(Tick::wave[5] == 2); // hurt: cull reads Health
    static_assert(Tick::wave_count == 3 && Tick::widest == 4);
    static_assert(Tick::access[4].commands && !Tick::access[0].exclusive);
    madi::EXPECT!(Tick::access[0].writes.test(World::id_of<Position>()));
    madi::EXPECT!(Tick::access[0].reads.test(World::id_of<Clock>()));
}

[[=madi::Suite{"schedule", "exclusive systems run alone"}]] constexpr void exclusive() {
    static_assert(Exclusive::access[1].exclusive);
    static_assert(Exclusive::wave[0] == 0 && Exclusive::wave[1] == 1 && Exclusive::wave[2] == 2);
    madi::EXPECT!(Exclusive::access[1].why_exclusive == "takes the whole world");
}

[[=madi::Suite{"schedule", "run is identical for 0, 1, 3, 7 workers"}]] void deterministic() {
    const std::uint64_t serial = run_frames(0);
    madi::REQUIRE!(serial != 0u);
    madi::EXPECT!(run_frames(1) == serial);
    madi::EXPECT!(run_frames(3) == serial);
    madi::EXPECT!(run_frames(7) == serial);
}

[[=madi::Suite{"schedule", "systems see the resources and commands apply"}]] void effects_visible() {
    auto w = filled(1000);
    auto ex = std::move(*hoshino::executor::open({.workers = 3}));
    auto cmds = std::move(*reisa::command_set<World>::open({.workers = Tick::widest}));
    auto stats = Tick::run(w, *ex, cmds);
    madi::REQUIRE!(stats.has_value());
    madi::EXPECT!(w.resource<Clock>().frame == 1u);
    madi::EXPECT!(stats->applied == 200u); // hp 0 for every fifth entity
    madi::EXPECT!(w.size() == 800u);
    auto small = std::move(*reisa::command_set<World>::open({.workers = 1}));
    madi::REQUIRE_MATCH!(Tick::run(w, *ex, small), {.error: reisa::error::invalid_argument});
}

[[=madi::Suite{"schedule","chunk command order is independent of executor width"}]] void parallel_spawn() {
    using Plan=reisa::schedule<World,^^add_rows>;
    auto a=filled(50000),b=filled(50000);
    auto serial=std::move(*hoshino::executor::open({}));
    auto ex=std::move(*hoshino::executor::open({.workers=3}));
    auto one=std::move(*reisa::command_set<World>::open({.workers=1}));
    auto many=std::move(*reisa::command_set<World>::open({.workers=4}));
    madi::EXPECT!(!Plan::run(a,*ex,one));
    madi::REQUIRE!(Plan::run(a,*serial,one) && Plan::run(b,*ex,many));
    madi::EXPECT!(a.size()>50000 && reisa::world_hash(a)==reisa::world_hash(b));
}
[[=madi::Suite{"schedule", "par_each_chunk matches each_chunk"}]] void par_each() {
    auto a = filled(50000), b = filled(50000);
    auto ex = std::move(*hoshino::executor::open({.workers = 5}));
    for (int k = 0; k < 3; ++k) {
        parallel_integrate(a.query<reisa::write<Position>, reisa::read<Velocity>>(), *ex);
        b.query<reisa::write<Position>, reisa::read<Velocity>>().each_chunk([](auto p, auto v, std::size_t n) {
            for (std::size_t i = 0; i < n; ++i)
                p.x[i] += v.x[i];
        });
    }
    madi::EXPECT!(hash(a) == hash(b));
}

[[=madi::Suite{"schedule", "executor: nested jobs and every item once"}]] void executor_items() {
    auto ex = std::move(*hoshino::executor::open({.workers = 6}));
    std::array<std::atomic<std::uint32_t>, 4096> hits{};
    for (int round = 0; round < 50; ++round) {
        ex->parallel_for(64, [&](std::uint32_t outer) {
            ex->parallel_for(64, [&](std::uint32_t inner) { hits[outer * 64 + inner].fetch_add(1); });
        });
    }
    bool ok = true;
    for (auto &h : hits)
        ok &= h.load() == 50u;
    madi::EXPECT!(ok);
    auto inline_ex = std::move(*hoshino::executor::open({}));
    std::uint32_t sum = 0;
    inline_ex->parallel_for(10, [&](std::uint32_t i) { sum += i; });
    madi::EXPECT!(sum == 45u);
}

[[=madi::Suite{"schedule", "executor slot reuse with oversubscribed producers and unequal job sizes"}]]
void slot_reuse() {
    // More publishers than slots. Each job captures a fresh stack token.
    // The last joined round must have published all writes to its caller.
    auto pool = hoshino::basic_executor<2>::open({.workers = 18});
    madi::REQUIRE!(pool.has_value());
    constexpr unsigned producers = 4, rounds = 512;
    std::array<unsigned, producers> finished{};
    std::array<std::atomic<unsigned>, producers> bad{};
    std::barrier start(producers);
    {
        std::array<std::jthread, producers> writers;
        for (unsigned p = 0; p < producers; ++p)
            writers[p] = std::jthread([&,p] {
                start.arrive_and_wait();
                std::array<std::atomic<unsigned>, 513> output{};
                for (unsigned r = 0; r < rounds; ++r) {
                    const unsigned token = 1 + p * rounds + r;
                    const unsigned n = p == 0 ? 513u : 2 + (r % 17);
                    (*pool)->parallel_for(n, [&](unsigned i) {
                        if (i >= n || output[i].exchange(token)) ++bad[p];
                        if (!i && r % 8 == 0)
                            (*pool)->parallel_for(9, [&](unsigned k) {
                                if (k >= 9) ++bad[p];
                            });
                    });
                    for (unsigned i = 0; i < n; ++i)
                        if (output[i].exchange(0) != token) ++bad[p];
                    ++finished[p];
                }
            });
    }
    for (unsigned p = 0; p < producers; ++p)
        madi::EXPECT!(finished[p] == rounds && !bad[p].load());
}

[[=madi::Suite{"schedule", "zero allocation in run"}]] void no_allocation() {
    auto w = filled(20000);
    auto ex = std::move(*hoshino::executor::open({.workers = 3}));
    auto cmds = std::move(*reisa::command_set<World>::open({.workers = Tick::widest}));
    (void)Tick::run(w, *ex, cmds); // first run creates query cache slots (slabs reserved at open)
    auto measured = madi::bench::count([&] {
        for (int f = 0; f < 60; ++f)
            (void)Tick::run(w, *ex, cmds);
    });
    madi::REQUIRE!(measured.has_value());
    madi::EXPECT!(measured->allocations_tracked);
    madi::EXPECT!(measured->allocations == 0u);
}

[[=madi::Suite{"schedule", "advice: tags, never-read"}]] void advice() {
    static_assert(Advised::advice.size() == 2);
    const std::string_view score = Advised::advice[0], tag = Advised::advice[1]; // component order
    madi::EXPECT!(tag.starts_with("reisa_tests::schedule_detail::Sleeping: an empty tag that 1 system(s) filter on"));
    madi::EXPECT!(score.starts_with("reisa_tests::schedule_detail::Score: written by 1 system(s) and read by none"));
    // Pos is loaded (+=) and Vel read: no advice for them. With an exclusive system, "never read"
    // cannot be shown; the tag advice stays.
    static_assert(AdvisedExclusive::advice.size() == 1);
    madi::EXPECT!(std::string_view{AdvisedExclusive::advice[0]}.starts_with("reisa_tests::schedule_detail::Sleeping:"));
}
[[=madi::Suite{"schedule", "listed systems drive storage inference"}]] void inferred() {
    static_assert(Listed::info_of<Dozing>.storage == reisa::backend_kind::table &&
                  Listed::info_of<Dozing>.rule == reisa::inference_rule::system_filtered);
    static_assert(Listed::info_of<Awake>.storage == reisa::backend_kind::tag);
    static_assert(Listed::info_of<Burst>.storage == reisa::backend_kind::sparse_set &&
                  Listed::info_of<Burst>.rule == reisa::inference_rule::never_read);
    static_assert(Listed::info_of<Pinned>.storage == reisa::backend_kind::table);
    static_assert(Listed::info_of<Position>.storage == reisa::backend_kind::table);
    static_assert(TakesWorld::info_of<Burst>.storage == reisa::backend_kind::table);
    // Without a schema, explain_layout keeps the defaults; the world explains its own decision.
    static_assert(reisa::explain_layout<Burst>().contains("table"));
    static_assert(Listed::explain<Burst>().contains("sparse_set"));
    static_assert(Listed::explain<Dozing>().contains("filters on"));

    using Tick = reisa::schedule<Listed, ^^drift<Listed>, ^^settle>; // a specialization or the template
    static_assert(!Tick::access[0].exclusive && !Tick::access[1].exclusive);
    static_assert(Tick::wave_count == 2); // drift reads Velocity, settle writes it
    auto w = std::move(*Listed::open({.capacity = 1u << 12, .max_tables = 16}));
    auto a = *w.spawn(Position{}, Velocity{1, 1, 0}, Burst{1, 2});
    auto b = *w.spawn(Position{}, Velocity{1, 1, 0}, Dozing{});
    madi::REQUIRE!(w.insert(a, Awake{}).has_value());
    auto ex = std::move(*hoshino::executor::open({.workers = 2}));
    auto cmds = std::move(*reisa::command_set<Listed>::open({.workers = Tick::widest}));
    madi::REQUIRE!(Tick::run(w, *ex, cmds).has_value());
    madi::EXPECT!(w.get<Position>(a)->x == 1.0f && w.get<Position>(b)->x == 0.0f);
    madi::EXPECT!(w.get<Velocity>(a)->y == 0.0f);
    madi::EXPECT!(w.get<Burst>(a)->decay == 2.0f);
    madi::REQUIRE!(w.remove<Burst>(a).has_value()); // a sparse_set: no row move
    madi::EXPECT!(w.get<Position>(a)->x == 1.0f);
}
[[=madi::Suite{"schedule", "basic_executor<J>: few slots overflow inline, run() takes any J"}]] void executor_capacity() {
    // Two slots and nested jobs: at most two parallel_for calls are in flight, the rest run inline
    // on their caller, and every item still runs exactly once.
    auto ex = std::move(*hoshino::basic_executor<2>::open({.workers = 4}));
    static_assert(hoshino::basic_executor<2>::max_jobs == 2 && hoshino::executor::max_jobs == 64);
    std::array<std::atomic<std::uint32_t>, 1024> hits{};
    for (int round = 0; round < 20; ++round)
        ex->parallel_for(32, [&](std::uint32_t outer) {
            ex->parallel_for(32, [&](std::uint32_t inner) { hits[outer * 32 + inner].fetch_add(1); });
        });
    bool ok = true;
    for (auto &h : hits)
        ok &= h.load() == 20u;
    madi::EXPECT!(ok);
    // A schedule runs on it, with the same result as on the default executor.
    auto a = filled(3000), b = filled(3000);
    auto big = std::move(*hoshino::executor::open({.workers = 3}));
    auto ca = std::move(*reisa::command_set<World>::open({.workers = Tick::widest}));
    auto cb = std::move(*reisa::command_set<World>::open({.workers = Tick::widest}));
    for (int f = 0; f < 3; ++f) {
        madi::REQUIRE!(Tick::run(a, *ex, ca).has_value());
        madi::REQUIRE!(Tick::run(b, *big, cb).has_value());
    }
    madi::EXPECT!(hash(a) == hash(b));
}

[[=madi::Suite{"schedule", "cpu placement: one worker per core, never the caller's core"}]] void cpu_placement() {
    std::array<hoshino::cpu_info, 256> cpus;
    const std::uint32_t n = hoshino::system_cpus(cpus);
    madi::REQUIRE!(n >= 1u);
    for (auto how : {hoshino::cpu_placement::physical_cores, hoshino::cpu_placement::largest_cache}) {
        const auto plan = hoshino::executor::plan({.workers = 8, .cpus = how});
        std::set<std::uint32_t> cores;
        bool ok = true;
        for (const std::uint32_t id : plan) {
            const std::span<const hoshino::cpu_info> all(cpus.data(), n);
            const auto it = std::ranges::find(all, id, &hoshino::cpu_info::id);
            ok &= it != all.end();
            if (it != all.end())
                ok &= cores.insert(it->core).second; // one set per core
        }
        madi::EXPECT!(ok);
        madi::EXPECT!(!plan.empty() || n == 1u);
    }
    madi::EXPECT!(hoshino::executor::plan({.workers = 8}).empty());                                  // any: no preference
    madi::EXPECT!(hoshino::executor::plan({.workers = 8, .cpus = hoshino::cpu_placement::physical_cores, .first_cpu = 2}).empty()); // pinning wins
    // Workers placed this way still run every item.
    auto ex = std::move(*hoshino::executor::open({.workers = 3, .cpus = hoshino::cpu_placement::largest_cache}));
    std::atomic<std::uint32_t> sum = 0;
    ex->parallel_for(1000, [&](std::uint32_t i) { sum.fetch_add(i); });
    madi::EXPECT!(sum.load() == 999u * 1000u / 2u);
}

[[=madi::Suite{"schedule", "10k ticks on 1, 4 and 8 workers: equal hashes"}]] void ten_thousand_ticks_workers() {
    const auto one = run_proof(1);
    const auto four = run_proof(4);
    const auto eight = run_proof(8);
    madi::REQUIRE!(one.ok && four.ok && eight.ok);
    madi::EXPECT!(one.live > 100u); // the world churned rather than died out
    madi::EXPECT!(four.sampled == one.sampled && eight.sampled == one.sampled);
    madi::EXPECT!(four.last == one.last && eight.last == one.last);
    madi::EXPECT!(four.live == one.live && eight.live == one.live);
}

[[=madi::Suite{"schedule", "per-tick entry points: effect bounds"}]] void tick_effects() {
    auto w = filled(16);
    auto ex = std::move(*hoshino::executor::open({.workers = 2}));
    auto cmds = std::move(*reisa::command_set<World>::open({.workers = Tick::widest}));
    auto ring = std::move(*reisa::rollback_ring::open({.slots = 2, .bytes_per_slot = 1u << 20}));
    const reisa::entity e = w.at(0);
    madi::EXPECT_EFFECTS!(w.spawn(Position{}, Velocity{}), madi::forbid{madi::allocate, madi::deallocate, madi::io, madi::blocking,
                                                                       madi::throws, madi::nondeterministic});
    madi::EXPECT_EFFECTS!(w.destroy(e), madi::forbid{madi::allocate, madi::deallocate, madi::io, madi::blocking, madi::throws,
                                                     madi::nondeterministic});
    madi::EXPECT_EFFECTS!(w.insert(e, Health{3}), madi::forbid{madi::allocate, madi::deallocate, madi::io, madi::blocking,
                                                              madi::throws, madi::nondeterministic});
    madi::EXPECT_EFFECTS!(w.remove<Velocity>(e), madi::forbid{madi::allocate, madi::deallocate, madi::io, madi::blocking,
                                                             madi::throws, madi::nondeterministic});
    madi::EXPECT_EFFECTS!(w.set(e, Position{1, 2, 3}), madi::forbid{madi::allocate, madi::deallocate, madi::io, madi::blocking,
                                                                   madi::throws, madi::nondeterministic});
    madi::EXPECT_EFFECTS!(w.get<Position>(e), madi::forbid{madi::allocate, madi::deallocate, madi::io, madi::blocking,
                                                          madi::throws, madi::nondeterministic, madi::static_write});
    madi::EXPECT_EFFECTS!(cmds.apply(w), madi::forbid{madi::allocate, madi::deallocate, madi::io, madi::blocking, madi::throws,
                                                      madi::nondeterministic});
    madi::EXPECT_EFFECTS!(Tick::run(w, *ex, cmds), madi::forbid{madi::allocate, madi::deallocate, madi::io, madi::throws, madi::blocking, madi::nondeterministic});
    madi::EXPECT_EFFECTS!(reisa::world_hash(w, 1), madi::forbid{madi::allocate, madi::deallocate, madi::io, madi::blocking,
                                                                madi::throws, madi::nondeterministic, madi::static_write});
    madi::EXPECT_EFFECTS!(ring.save(w, 1), madi::forbid{madi::allocate, madi::deallocate, madi::io, madi::blocking, madi::throws,
                                                        madi::nondeterministic});
    madi::EXPECT_EFFECTS!(ring.restore(w, 1), madi::forbid{madi::allocate, madi::deallocate, madi::io, madi::blocking,
                                                           madi::throws, madi::nondeterministic});
    madi::EXPECT!(w.size() == 16u); // nothing above ran
}
}
