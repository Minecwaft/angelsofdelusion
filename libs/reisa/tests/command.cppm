export module reisa_tests.command;
import std;
import madi;
import madi.bench;
import reisa;

namespace reisa_tests::command_detail {
struct Position {
    float x, y, z;
    constexpr bool operator==(const Position &) const = default;
};
struct Velocity {
    float x, y, z;
};
struct [[=reisa::sparse_set{}]] Health {
    std::int32_t hp;
    constexpr bool operator==(const Health &) const = default;
};
struct Marked {};

using World = reisa::world<reisa::schema<Position, Velocity, Health, Marked>>;
using Commands = reisa::command_set<World>;

inline World open_world() { return std::move(*World::open({.capacity = 1u << 18, .max_tables = 32})); }

// An order-sensitive hash of the whole world: every entity's handle and components, in query
// order (which depends only on the order of structural changes).
inline std::uint64_t world_hash(World &w) {
    std::uint64_t h = 0xcbf29ce484222325ULL;
    auto mix = [&](std::uint64_t v) { h = (h ^ v) * 0x100000001b3ULL; };
    w.query<reisa::read<Position>, reisa::optional<reisa::read<Health>>>().each(
        [&](reisa::entity e, const Position &p, const Health *hp) {
            mix(e.bits);
            mix(std::bit_cast<std::uint32_t>(p.x));
            mix(hp ? static_cast<std::uint64_t>(hp->hp) : 0xffff);
            mix(w.has<Marked>(e));
        });
    mix(w.size());
    return h;
}

inline std::uint64_t run_parallel(std::uint32_t workers) {
    auto w = open_world();
    std::vector<reisa::entity> es;
    for (std::uint32_t i = 0; i < 8192; ++i)
        es.push_back(*w.spawn(Position{static_cast<float>(i), 0, 0}, Velocity{}));
    auto cmds = std::move(*Commands::open({.workers = workers, .bytes_per_worker = 1u << 20}));
    constexpr std::uint32_t items = 8192 / 64;
    {
        std::vector<std::jthread> threads;
        for (std::uint32_t t = 0; t < workers; ++t)
            threads.emplace_back([&, t] {
                auto &buf = cmds.buffer(t);
                for (std::uint32_t item = t; item < items; item += workers) {
                    buf.begin(0, item);
                    for (std::uint32_t r = 0; r < 64; ++r) {
                        const std::uint32_t i = item * 64 + r;
                        const reisa::entity e = es[i];
                        if (i % 3 == 0)
                            (void)buf.insert(e, Health{static_cast<std::int32_t>(i)});
                        if (i % 5 == 0)
                            (void)buf.insert(e, Marked{});
                        if (i % 7 == 0)
                            (void)buf.destroy(e);
                        if (i % 11 == 0) {
                            auto child = buf.spawn(Position{-static_cast<float>(i), 1, 0});
                            (void)buf.insert(*child, Health{-1});
                        }
                    }
                }
            });
    }
    auto stats = cmds.apply(w);
    if (!stats)
        return 0;
    return world_hash(w) ^ (std::uint64_t{stats->failed} << 48);
}
}

export namespace reisa_tests::command {
using namespace reisa_tests::command_detail;

[[=madi::Suite{"command", "a deferred spawn is one record placed in its final table"}]] void packed_spawn() {
    auto w = open_world();
    auto cmds = std::move(*Commands::open({.workers = 1, .bytes_per_worker = 4096}));
    auto &b = cmds.buffer(0);
    b.begin(0, 0);
    auto x = b.spawn(Marked{}, Health{4}, Velocity{1, 2, 3}, Position{5, 6, 7}); // reverse id order
    auto y = b.spawn();
    madi::REQUIRE!(x.has_value() && y.has_value());
    madi::EXPECT!(b.size() == 2u);
    auto stats = cmds.apply(w);
    madi::REQUIRE!(stats.has_value());
    madi::EXPECT!(stats->applied == 2u && stats->failed == 0u);
    madi::EXPECT!(w.size() == 2u);
    std::uint32_t found = 0;
    w.query<reisa::read<Position>, reisa::read<Velocity>, reisa::read<Health>, reisa::with<Marked>>().each(
        [&](const Position &p, const Velocity &v, const Health &h) {
            found += p.x == 5.0f && p.z == 7.0f && v.y == 2.0f && h.hp == 4;
        });
    madi::EXPECT!(found == 1u);
    madi::EXPECT!(w.tables().table_count() == 2u);
}

[[=madi::Suite{"command", "recorded commands apply in key order"}]] void basic_apply() {
    auto w = open_world();
    auto a = *w.spawn(Position{1, 2, 3});
    auto cmds = std::move(*Commands::open({.workers = 2, .bytes_per_worker = 4096}));
    auto &b0 = cmds.buffer(0);
    auto &b1 = cmds.buffer(1);
    b1.begin(0, 1);
    madi::REQUIRE_MATCH!(b1.set(a, Position{9, 9, 9}), {.value}); // later key: wins
    b0.begin(0, 0);
    madi::REQUIRE_MATCH!(b0.set(a, Position{5, 5, 5}), {.value});
    madi::REQUIRE_MATCH!(b0.insert(a, Health{3}), {.value});
    auto child = b0.spawn(Position{7, 0, 0}, Marked{});
    madi::REQUIRE!(child.has_value());
    madi::EXPECT!(child->kind() == reisa::entity_kind::pending);
    madi::REQUIRE_MATCH!(b0.insert(*child, Health{8}), {.value});
    madi::EXPECT!(w.size() == 1u); // nothing applied yet
    auto stats = cmds.apply(w);
    madi::REQUIRE!(stats.has_value());
    madi::EXPECT!(stats->applied == 5u && stats->failed == 0u); // a spawn is one command
    madi::REQUIRE_MATCH!(w.get<Position>(a), {.value: Position{9, 9, 9}});
    madi::REQUIRE_MATCH!(w.get<Health>(a), {.value: Health{3}});
    madi::EXPECT!(w.size() == 2u);
    std::uint32_t found = 0;
    w.query<reisa::read<Position>, reisa::read<Health>, reisa::with<Marked>>().each(
        [&](const Position &p, const Health &h) { found += p.x == 7.0f && h.hp == 8; });
    madi::EXPECT!(found == 1u);
    madi::EXPECT!(cmds.buffer(0).size() == 0u); // emptied by apply
}

[[=madi::Suite{"command", "stale targets fail without stopping the apply"}]] void stale_targets() {
    auto w = open_world();
    auto a = *w.spawn(Position{});
    auto cmds = std::move(*Commands::open({.workers = 1, .bytes_per_worker = 4096}));
    auto &b = cmds.buffer(0);
    (void)b.destroy(a);
    (void)b.insert(a, Health{1}); // a is dead by then
    (void)b.remove<Velocity>(*w.spawn(Position{})); // component missing
    auto s = cmds.apply(w);
    madi::REQUIRE!(s.has_value());
    madi::EXPECT!(s->applied == 1u && s->failed == 2u);
}

[[=madi::Suite{"command", "a full buffer returns queue_full"}]] void full_buffer() {
    auto w = open_world();
    auto a = *w.spawn(Position{});
    constexpr unsigned capacity = 3 * sizeof(reisa::command_header) + 2 * 16;
    auto cmds = std::move(*Commands::open({.workers = 1, .bytes_per_worker = capacity, .creates_per_worker = 1}));
    auto &b = cmds.buffer(0);
    madi::REQUIRE_MATCH!(b.set(a, Position{}), {.value});
    madi::REQUIRE_MATCH!(b.set(a, Position{}), {.value});
    madi::REQUIRE_MATCH!(b.set(a, Position{}), {.error: reisa::error::queue_full});
    madi::REQUIRE_MATCH!(b.spawn(), {.value});
    madi::EXPECT!(b.bytes_used() == capacity);
    madi::REQUIRE_MATCH!(b.spawn(), {.error: reisa::error::queue_full}); // creates_per_worker
}

[[=madi::Suite{"command", "static IDs cannot read a following command as payload"}]] void short_value() {
    auto w = open_world();
    const Position initial{1, 2, 3};
    auto a = *w.spawn(initial, Velocity{});
    auto cmds = std::move(*Commands::open({.bytes_per_worker = 64}));
    auto &b = cmds.buffer(0);
    std::array<std::byte, 1> bytes{};
    madi::REQUIRE!(b.set_id(a, reisa::component_id{World::id_of<Position>()}, bytes).has_value());
    madi::REQUIRE!(b.remove<Velocity>(a).has_value());
    auto stats = cmds.apply(w);
    madi::REQUIRE!(stats && stats->failed == 1 && stats->applied == 1);
    madi::EXPECT!(w.get<Position>(a) == initial && !w.has<Velocity>(a));
}

[[=madi::Suite{"command", "apply is identical for 1, 2, 4 and 8 workers"}]] void deterministic() {
    const std::uint64_t one = run_parallel(1);
    madi::REQUIRE!(one != 0u);
    madi::EXPECT!(run_parallel(2) == one);
    madi::EXPECT!(run_parallel(4) == one);
    madi::EXPECT!(run_parallel(8) == one);
}

[[=madi::Suite{"command", "queries report iteration for the debug guard"}]] void iterating_flag() {
    auto w = open_world();
    (void)w.spawn(Position{});
    bool inside = false;
    w.query<reisa::read<Position>>().each([&](const Position &) { inside = w.iterating(); });
    madi::EXPECT!(inside);
    madi::EXPECT!(!w.iterating());
}

[[=madi::Suite{"command", "recording and apply do not allocate"}]] void no_allocation() {
    auto w = open_world();
    std::vector<reisa::entity> es;
    for (std::uint32_t i = 0; i < 4096; ++i)
        es.push_back(*w.spawn(Position{}));
    auto cmds = std::move(*Commands::open({.workers = 2, .bytes_per_worker = 1u << 20}));
    auto measured = madi::bench::count([&] {
        for (int frame = 0; frame < 4; ++frame) {
            for (std::uint32_t i = 0; i < 4096; ++i) {
                auto &b = cmds.buffer(i % 2);
                b.begin(0, i);
                (void)b.insert(es[i], Health{1});
                (void)b.remove<Health>(es[i]);
                if (i % 64 == 0)
                    (void)b.spawn(Position{}, Marked{});
            }
            (void)cmds.apply(w);
        }
    });
    madi::REQUIRE!(measured.has_value());
    madi::EXPECT!(measured->allocations_tracked);
    madi::EXPECT!(measured->allocations == 0u);
}
[[=madi::Suite{"command", "bulk preflight and sparse/dense ordered drain"}]] void bulk() {
    auto w=open_world();
    auto cmds=std::move(*Commands::open({.workers=1,.bytes_per_worker=4096,.creates_per_worker=3}));
    auto& b=cmds.buffer(0);
    b.begin(0,0);
    std::array<reisa::entity,4> pending{};
    std::array<Position,4> p{};
    std::array<Velocity,4> v{};
    std::span<const Position> pos(p);
    std::span<const Velocity> vel(v);
    madi::EXPECT!(!b.spawn_bulk(pending,pos,vel) && !b.size());
    auto ok=b.spawn_bulk(std::span(pending).first(3),pos.first(3),vel.first(3));
    madi::REQUIRE!(ok && pending[0]!=pending[2]);
    auto applied=cmds.apply(w);
    madi::REQUIRE!(applied && applied->applied==3 && !applied->failed);
    auto sparse=std::move(*reisa::dirty_queue::open(130)), dense=std::move(*reisa::dirty_queue::open(130,0));
    for(auto q:{&sparse,&dense}) for(auto i:{2u,0u,2u,1u})
        madi::REQUIRE!(q->mark(w,w.at(i)).has_value());
    auto stale=w.at(1);
    madi::REQUIRE!(w.destroy(stale).has_value());
    for(auto q:{&sparse,&dense}) {
        unsigned code=0;
        q->drain(w,[&](reisa::entity e) noexcept { code=10*code+e.index()+1; });
        madi::EXPECT!(code==13 && !q->size() && !q->mark(w,stale));
    }
}
[[=madi::Suite{"command","adaptive bulk updates respect generations, migration and queue bounds"}]]
void adaptive() {
    auto w=open_world();
    for (unsigned i=0;i<68;++i) madi::REQUIRE!(w.spawn(Position{}).has_value());
    auto q=std::move(*reisa::dirty_queue::open(64));
    madi::EXPECT!(!q.mark(w,w.at(64)));
    for (auto count : {8u,9u,15u,16u,17u,64u}) {
        for (unsigned i=0;i<count;++i) {
            madi::REQUIRE!(q.mark(w,w.at(i)).has_value());
            madi::REQUIRE!(q.mark(w,w.at(i)).has_value());
        }
        auto stale=w.at(0);
        madi::REQUIRE!(w.destroy(stale).has_value());
        auto fresh=w.spawn(Position{});
        madi::REQUIRE!(fresh && fresh->index()==0 && *fresh!=stale);
        madi::REQUIRE!(w.insert(w.at(1),Velocity{}).has_value());
        madi::REQUIRE!(w.remove<Position>(w.at(2)).has_value());
        auto audit=madi::bench::count([&] {
            q.drain_bulk<Position>(w,reisa::order_independent{},[](Position& p) noexcept { ++p.x; });
        });
        madi::REQUIRE!(audit && audit->allocations_tracked && !audit->allocations && !q.size());
        madi::REQUIRE!(w.remove<Velocity>(w.at(1)).has_value());
        madi::REQUIRE!(w.insert(w.at(2),Position{}).has_value());
        for (unsigned i=0;i<68;++i) {
            madi::EXPECT!(w.get<Position>(w.at(i))->x == float(i<count && i!=0 && i!=2));
            madi::REQUIRE!(w.set(w.at(i),Position{}).has_value());
        }
    }
}
}
