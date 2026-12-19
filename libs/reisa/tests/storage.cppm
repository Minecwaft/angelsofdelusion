export module reisa_tests.storage;
import std;
import madi;
import madi.bench;
import reisa;

namespace reisa_tests::storage_detail {
struct Position {
    float x, y, z;
    constexpr bool operator==(const Position &) const = default;
};
struct [[=reisa::sparse_set{}]] Burning {
    float seconds;
    constexpr bool operator==(const Burning &) const = default;
};
struct [[=reisa::rare{}]] Boss {
    std::uint32_t phase;
    constexpr bool operator==(const Boss &) const = default;
};
struct Stunned {};
struct [[=reisa::fragmenting{}]] Player {};
struct [[=reisa::resource{}]] Clock {
    std::uint64_t tick;
};
struct Wide {
    std::array<float, 20> v; // 80 bytes: inferred table + aos
};
struct [[=reisa::soa{}]] Many {
    float a, b, c, d, e, f, g, h, i; // 9 fields, but annotated soa: the annotation wins
};

template <class T> struct counting_store {
    using component_type = T;
    using hot_header = typename reisa::sparse_set_store<T>::hot_header;
    reisa::sparse_set_store<T> inner;
    std::uint32_t inserts = 0;

    static reisa::result<counting_store> open(std::uint32_t capacity) noexcept {
        auto s = reisa::sparse_set_store<T>::open(capacity);
        if (!s)
            return std::unexpected(s.error());
        counting_store c;
        c.inner = std::move(*s);
        return c;
    }
    reisa::result<void> insert(reisa::entity e, const T &v) noexcept {
        ++inserts;
        return inner.insert(e, v);
    }
    reisa::result<void> erase(reisa::entity e) noexcept { return inner.erase(e); }
    bool contains(reisa::entity e) const noexcept { return inner.contains(e); }
    const T *find(reisa::entity e) const noexcept { return inner.find(e); }
    T *find_mut(reisa::entity e) noexcept { return inner.find_mut(e); }
    std::uint32_t size() const noexcept { return inner.size(); }
    void clear() noexcept { inner.clear(); }
    reisa::backend_stats stats() const noexcept { return inner.stats(); }
    template <class Fn> void for_each(Fn &&fn) const { inner.for_each(fn); }
};
struct [[=reisa::backend{^^counting_store}]] Cell {
    std::int32_t x, y;
    constexpr bool operator==(const Cell &) const = default;
};

using World = reisa::world<reisa::schema<Position, Burning, Boss, Stunned, Player, Clock, Wide, Many, Cell>>;

template <class Store, class Make> void model_check(Make make, std::uint64_t seed) {
    using T = typename Store::component_type;
    constexpr std::uint32_t capacity = 4096;
    auto opened = Store::open(capacity);
    madi::REQUIRE!(opened.has_value());
    Store s = std::move(*opened);
    std::vector<std::uint32_t> generation(capacity, 1);
    std::vector<std::optional<T>> model(capacity);
    std::mt19937_64 rng{seed};
    for (std::uint32_t step = 0; step < 100'000; ++step) {
        const auto i = static_cast<std::uint32_t>(rng() % capacity);
        const reisa::entity e = reisa::entity::make(i, generation[i]);
        switch (rng() % 4) {
        case 0: {
            const T v = make(step);
            const auto r = s.insert(e, v);
            madi::REQUIRE!(r.has_value() == !model[i].has_value());
            if (!model[i])
                model[i] = v;
            break;
        }
        case 1: {
            const auto r = s.erase(e);
            madi::REQUIRE!(r.has_value() == model[i].has_value());
            model[i].reset();
            break;
        }
        case 2: { // retire the index: erase, then bump the generation
            if (model[i])
                madi::REQUIRE!(s.erase(e).has_value());
            model[i].reset();
            ++generation[i];
            break;
        }
        default: {
            const T *p = s.find(e);
            madi::REQUIRE!((p != nullptr) == model[i].has_value());
            if (p && !std::is_empty_v<T>)
                madi::REQUIRE!(std::memcmp(p, &*model[i], sizeof(T)) == 0);
            break;
        }
        }
    }
    std::uint32_t expected = 0, visited = 0;
    for (const auto &m : model)
        expected += m.has_value();
    madi::EXPECT!(s.size() == expected);
    s.for_each([&](reisa::entity e, const T &) {
        ++visited;
        madi::EXPECT!(model[e.index()].has_value());
    });
    madi::EXPECT!(visited == expected);
    s.clear();
    madi::EXPECT!(s.size() == 0u);
}
}

export namespace reisa_tests::storage {
using namespace reisa_tests::storage_detail;

[[=madi::Suite{"storage", "inference follows the rules and annotations"}, =madi::constant]]
constexpr void inference() {
    madi::EXPECT!(World::info_of<Position>.storage == reisa::backend_kind::table);
    madi::EXPECT!(World::info_of<Position>.kind == reisa::default_layout);
    madi::EXPECT!(World::info_of<Burning>.storage == reisa::backend_kind::sparse_set);
    madi::EXPECT!(World::info_of<Boss>.storage == reisa::backend_kind::paged);
    madi::EXPECT!(World::info_of<Stunned>.storage == reisa::backend_kind::tag);
    madi::EXPECT!(World::info_of<Player>.storage == reisa::backend_kind::table);
    madi::EXPECT!(World::info_of<Clock>.storage == reisa::backend_kind::singleton);
    madi::EXPECT!(World::info_of<Wide>.rule == reisa::inference_rule::wide_component);
    madi::EXPECT!(World::info_of<Wide>.kind == reisa::layout::aos);
    madi::EXPECT!(World::info_of<Many>.kind == reisa::layout::soa);
    madi::EXPECT!(World::info_of<Cell>.storage == reisa::backend_kind::user);
    madi::EXPECT!(reisa::explain_layout<Stunned>() == std::string_view{"Stunned: tag, aos (empty type: non-fragmenting tag)"});
    madi::EXPECT!(reisa::explain_layout<Position, reisa::layout::soa>() ==
                  std::string_view{"Position: table, soa (data component: table with the annotated or default layout)"});
}

[[=madi::Suite{"storage", "every backend models storage_backend"}, =madi::constant]]
constexpr void concept_models() {
    madi::EXPECT!(reisa::storage_backend<reisa::sparse_set_store<Burning>>);
    madi::EXPECT!(reisa::storage_backend<reisa::paged_store<Boss>>);
    madi::EXPECT!(reisa::storage_backend<reisa::tag_store<Stunned>>);
    madi::EXPECT!(reisa::storage_backend<counting_store<Cell>>);
}

[[=madi::Suite{"storage", "sparse_set matches a reference model"}]] void sparse_model() {
    model_check<reisa::sparse_set_store<Burning>>([](std::uint32_t s) { return Burning{static_cast<float>(s)}; }, 0x5a1);
}
[[=madi::Suite{"storage", "paged matches a reference model"}]] void paged_model() {
    model_check<reisa::paged_store<Boss>>([](std::uint32_t s) { return Boss{s}; }, 0x5a2);
}
// Tags are keyed by index: the model above erases before reusing an index, as the world does.
[[=madi::Suite{"storage", "tag matches a reference model"}]] void tag_model() {
    model_check<reisa::tag_store<Stunned>>([](std::uint32_t) { return Stunned{}; }, 0x5a3);
}

[[=madi::Suite{"storage", "a world routes each component to its backend"}]] void routing() {
    auto w = std::move(*World::open({.capacity = 1024, .max_tables = 16}));
    auto e = w.spawn(Position{1, 2, 3}, Burning{4}, Boss{2}, Stunned{}, Cell{5, 6});
    madi::REQUIRE!(e.has_value());
    madi::EXPECT!(w.has<Burning>(*e) && w.has<Boss>(*e) && w.has<Stunned>(*e) && w.has<Cell>(*e));
    madi::EXPECT!(w.storage<Cell>().inserts == 1u);
    madi::REQUIRE_MATCH!(w.get<Burning>(*e), {.value: Burning{4}});
    madi::REQUIRE_MATCH!(w.patch<Boss>(*e, [](Boss &b) { ++b.phase; }), {.value});
    madi::REQUIRE_MATCH!(w.get<Boss>(*e), {.value: Boss{3}});
    madi::REQUIRE_MATCH!(w.set(*e, Cell{7, 8}), {.value});
    madi::REQUIRE_MATCH!(w.get<Cell>(*e), {.value: Cell{7, 8}});
    // Non-table components never move the row: the entity stays in the {Position} table.
    const auto tables_before = w.tables().table_count();
    madi::REQUIRE_MATCH!(w.remove<Stunned>(*e), {.value});
    madi::REQUIRE_MATCH!(w.remove<Burning>(*e), {.value});
    madi::REQUIRE_MATCH!(w.insert(*e, Burning{9}), {.value});
    madi::REQUIRE_MATCH!(w.insert(*e, Burning{9}), {.error: reisa::error::already_present});
    madi::EXPECT!(w.tables().table_count() == tables_before);
    madi::REQUIRE_MATCH!(w.get<Position>(*e), {.value: Position{1, 2, 3}});
    madi::REQUIRE_MATCH!(w.insert(*e, Player{}), {.value});
    madi::EXPECT!(w.tables().table_count() == tables_before + 1);
    madi::REQUIRE_MATCH!(w.destroy(*e), {.value});
    madi::EXPECT!(w.storage<Burning>().size() == 0u && w.storage<Boss>().size() == 0u &&
                  w.storage<Stunned>().size() == 0u && w.storage<Cell>().size() == 0u);
    auto f = w.spawn(Position{});
    madi::REQUIRE!(f.has_value());
    madi::EXPECT!(f->index() == e->index()); // one entity was alive, so its slot is the only free one
    madi::EXPECT!(!w.has<Stunned>(*f) && !w.has<Burning>(*f));
}

[[=madi::Suite{"storage", "resources live once per world"}]] void resources() {
    auto w = std::move(*World::open({.capacity = 64, .max_tables = 16}));
    madi::EXPECT!(w.resource<Clock>().tick == 0u);
    w.resource<Clock>().tick = 41;
    ++w.resource<Clock>().tick;
    const World &cw = w;
    madi::EXPECT!(cw.resource<Clock>().tick == 42u);
}

[[=madi::Suite{"storage", "backend churn does not allocate"}]] void churn_no_allocation() {
    auto w = std::move(*World::open({.capacity = 1u << 16, .max_tables = 16}));
    std::vector<reisa::entity> es;
    for (std::uint32_t i = 0; i < 10'000; ++i)
        es.push_back(*w.spawn(Position{}));
    auto measured = madi::bench::count([&] {
        for (int round = 0; round < 4; ++round) {
            for (auto e : es) {
                (void)w.insert(e, Burning{1});
                (void)w.insert(e, Stunned{});
                (void)w.insert(e, Boss{1});
            }
            for (auto e : es) {
                (void)w.remove<Burning>(e);
                (void)w.remove<Stunned>(e);
                (void)w.remove<Boss>(e);
            }
        }
    });
    madi::REQUIRE!(measured.has_value());
    madi::EXPECT!(measured->allocations_tracked);
    madi::EXPECT!(measured->allocations == 0u);
    madi::EXPECT!(w.storage<Burning>().size() == 0u);
}
namespace cold_detail {
struct Mover { // aos by default; the cold fields make it split
    float x, y;
    [[=reisa::cold{}]] std::uint64_t spawned_at;
    std::uint32_t flags;
    std::uint32_t pad;
    [[=reisa::cold{}]] std::array<float, 8> history;
};
struct [[=reisa::soa{}]] Column { // soa: the cold column goes after the hot ones
    [[=reisa::cold{}]] double audit;
    float a, b;
};
struct Speed {
    float v;
};
using ColdWorld = reisa::world<reisa::schema<Mover, Column, Speed, reisa::capacity<4096>,
                                             reisa::archetype<Mover>, reisa::archetype<Mover, Speed>>>;
inline Mover mover(std::uint32_t i) {
    Mover m{};
    m.x = static_cast<float>(i);
    m.y = -static_cast<float>(i);
    for (std::uint32_t k = 0; k < 8; ++k)
        m.history[k] = static_cast<float>(i * 8 + k);
    m.flags = i * 3;
    m.spawned_at = std::uint64_t{i} << 33;
    m.pad = 0;
    return m;
}
inline bool same(const Mover &a, const Mover &b) { return std::memcmp(&a, &b, sizeof a) == 0; }
}

[[=madi::Suite{"storage", "cold fields: split and soa placement"}, =madi::constant]]
constexpr void cold_plan() {
    using namespace cold_detail;
    constexpr reisa::component_info m = ColdWorld::info_of<Mover>;
    madi::EXPECT!(m.kind == reisa::layout::split);
    madi::EXPECT!(m.hot_size == 16u);                    // x, y, flags, pad
    madi::EXPECT!(m.row_bytes == 16u + 8u + 32u);        // hot row, spawned_at, history
    madi::EXPECT!(m.fields[0].prefix == 0u && m.fields[1].prefix == 4u && m.fields[3].prefix == 8u && m.fields[4].prefix == 12u);
    madi::EXPECT!(m.fields[2].cold && m.fields[2].prefix == 0u && m.fields[5].cold && m.fields[5].prefix == 8u);
    constexpr reisa::component_info c = ColdWorld::info_of<Column>;
    madi::EXPECT!(c.kind == reisa::layout::soa);
    madi::EXPECT!(c.fields[1].prefix == 0u && c.fields[2].prefix == 4u && c.fields[0].prefix == 8u);
}

[[=madi::Suite{"storage", "cold fields: rows move, iterate and snapshot intact"}]] void cold_rows() {
    using namespace cold_detail;
    auto w = std::move(*ColdWorld::open({.max_tables = 16}));
    madi::EXPECT!(w.stats().entity_capacity == 4096u); // capacity<4096>
    std::vector<reisa::entity> es;
    for (std::uint32_t i = 0; i < 300; ++i)
        es.push_back(*w.spawn(mover(i), Column{static_cast<double>(i), 1.0f * i, 2.0f * i}));
    for (std::uint32_t i = 0; i < 300; i += 3)
        madi::REQUIRE!(w.insert(es[i], Speed{1.0f}).has_value());
    for (std::uint32_t i = 0; i < 300; i += 6)
        madi::REQUIRE!(w.remove<Speed>(es[i]).has_value());
    madi::REQUIRE!(w.destroy(es[7]).has_value());
    bool ok = true;
    for (std::uint32_t i = 0; i < 300; ++i) {
        if (i == 7)
            continue;
        ok &= same(*w.get<Mover>(es[i]), mover(i));
        const Column c = *w.get<Column>(es[i]);
        ok &= c.audit == static_cast<double>(i) && c.a == 1.0f * i && c.b == 2.0f * i;
    }
    madi::EXPECT!(ok);
    std::uint32_t rows = 0;
    w.query<reisa::write<Mover>>().each_chunk([&](auto m, std::uint32_t n) {
        if (n >= 2) {
            madi::EXPECT!(reinterpret_cast<const std::byte *>(&m.x[1]) - reinterpret_cast<const std::byte *>(&m.x[0]) == 16);
            madi::EXPECT!(&m.history[1] == &m.history[0] + 1);
        }
        for (std::uint32_t i = 0; i < n; ++i)
            m.flags[i] += 1;
        rows += n;
    });
    madi::EXPECT!(rows == 299u);
    std::uint64_t sum = 0;
    w.query<reisa::read<Mover>>().each([&](const Mover &m) { sum += m.flags + m.spawned_at % 7; });
    madi::EXPECT!(sum > 0u);
    auto ring = std::move(*reisa::rollback_ring::open({.slots = 2, .bytes_per_slot = 1u << 22}));
    madi::REQUIRE!(ring.save(w, 0).has_value());
    const auto before = reisa::world_hash(w, 1);
    w.query<reisa::write<Mover>>().each([](Mover &m) { m.history[3] = 0; });
    madi::EXPECT!(reisa::world_hash(w, 1) != before);
    madi::REQUIRE!(ring.restore(w, 0).has_value());
    madi::EXPECT!(reisa::world_hash(w, 1) == before);
    madi::EXPECT!(w.get<Mover>(es[5])->history[3] == static_cast<float>(5 * 8 + 3));
}

[[=madi::Suite{"storage", "archetype<Ts...> tables exist and are linked at open"}]] void declared_archetypes() {
    using namespace cold_detail;
    auto w = std::move(*ColdWorld::open({.max_tables = 16}));
    const std::uint32_t at_open = w.stats().tables;
    madi::EXPECT!(at_open == 3u); // the empty table, then the two declared ones
    madi::EXPECT!(w.tables().mask(1).test(ColdWorld::id_of<Mover>()) && !w.tables().mask(1).test(ColdWorld::id_of<Speed>()));
    madi::EXPECT!(w.tables().mask(2).test(ColdWorld::id_of<Speed>()));
    auto e = *w.spawn(mover(1));
    madi::REQUIRE!(w.insert(e, Speed{2.0f}).has_value());
    madi::REQUIRE!(w.remove<Speed>(e).has_value());
    madi::EXPECT!(w.stats().tables == at_open); // nothing created
    // An explicit capacity still wins over capacity<N>.
    auto small = std::move(*ColdWorld::open({.capacity = 64, .max_tables = 16}));
    madi::EXPECT!(small.stats().entity_capacity == 64u);
}
namespace group_detail {
struct [[=reisa::sparse_set{}]] Mana {
    float v;
};
struct [[=reisa::sparse_set{}]] Regen {
    float rate;
};
struct [[=reisa::sparse_set{}]] Aura {
    std::uint32_t id;
};
using GroupWorld = reisa::world<reisa::schema<cold_detail::Speed, Mana, Regen, Aura, reisa::group<Mana, Regen>>>;
}

[[=madi::Suite{"storage", "group<Ts...> keeps members packed through churn"}]] void owning_group() {
    using namespace group_detail;
    auto w = std::move(*GroupWorld::open({.capacity = 1024, .max_tables = 8}));
    std::vector<reisa::entity> es;
    for (std::uint32_t i = 0; i < 200; ++i)
        es.push_back(*w.spawn(cold_detail::Speed{static_cast<float>(i)}));
    std::vector<int> mana(200, 0), regen(200, 0); // model: has Mana, has Regen
    std::vector<bool> alive(200, true);
    std::uint64_t rng = 0x2545F4914F6CDD1DULL;
    auto next = [&] {
        rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
        return rng;
    };
    auto check = [&] {
        std::uint32_t want = 0;
        for (std::uint32_t i = 0; i < 200; ++i)
            want += alive[i] && mana[i] && regen[i];
        madi::EXPECT!(w.group_size<Mana, Regen>() == want);
        madi::EXPECT!(w.group_size<Regen, Mana>() == want); // any order names the group
        std::uint32_t seen = 0;
        bool ok = true;
        w.each_group<Mana, Regen>([&](reisa::entity e, Mana &m, Regen &r) {
            ++seen;
            const auto i = static_cast<std::uint32_t>(w.get<cold_detail::Speed>(e)->v);
            ok &= alive[i] && mana[i] && regen[i] && m.v == static_cast<float>(i) && r.rate == 2.0f * i;
        });
        madi::EXPECT!(ok && seen == want);
    };
    for (std::uint32_t step = 0; step < 3000; ++step) {
        const std::uint32_t i = next() % 200, op = next() % 10;
        if (!alive[i])
            continue;
        if (op < 3 && !mana[i]) {
            madi::REQUIRE!(w.insert(es[i], Mana{static_cast<float>(i)}).has_value());
            mana[i] = 1;
        } else if (op < 6 && !regen[i]) {
            madi::REQUIRE!(w.insert(es[i], Regen{2.0f * i}).has_value());
            regen[i] = 1;
        } else if (op == 6 && mana[i]) {
            madi::REQUIRE!(w.remove<Mana>(es[i]).has_value());
            mana[i] = 0;
        } else if (op == 7 && regen[i]) {
            madi::REQUIRE!(w.remove<Regen>(es[i]).has_value());
            regen[i] = 0;
        } else if (op == 8 && step % 5 == 0) {
            madi::REQUIRE!(w.destroy(es[i]).has_value());
            alive[i] = false;
        } else if (op == 9) {
            (void)w.insert(es[i], Aura{i}); // not in the group
        }
        if (step % 50 == 0)
            check();
    }
    check();
    float total = 0;
    w.each_group_chunk<Mana, Regen>([&](std::uint32_t n, Mana *m, Regen *r) {
        for (std::uint32_t k = 0; k < n; ++k)
            total += m[k].v + r[k].rate;
    });
    madi::EXPECT!(total > 0.0f || w.group_size<Mana, Regen>() == 0u);
    auto ring = std::move(*reisa::rollback_ring::open({.slots = 2, .bytes_per_slot = 1u << 20}));
    madi::REQUIRE!(ring.save(w, 0).has_value());
    const std::uint32_t before = w.group_size<Mana, Regen>();
    for (std::uint32_t i = 0; i < 200; ++i)
        if (alive[i] && mana[i])
            (void)w.remove<Mana>(es[i]);
    madi::EXPECT!(w.group_size<Mana, Regen>() == 0u);
    madi::REQUIRE!(ring.restore(w, 0).has_value());
    madi::EXPECT!(w.group_size<Mana, Regen>() == before);
    check();
    auto measured = madi::bench::count([&] {
        for (std::uint32_t i = 0; i < 200; ++i)
            if (alive[i] && mana[i])
                (void)w.remove<Mana>(es[i]);
        for (std::uint32_t i = 0; i < 200; ++i)
            if (alive[i] && mana[i])
                (void)w.insert(es[i], Mana{static_cast<float>(i)});
    });
    madi::REQUIRE!(measured.has_value());
    madi::EXPECT!(measured->allocations_tracked && measured->allocations == 0u);
    check();
}
}
