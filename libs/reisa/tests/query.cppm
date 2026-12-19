export module reisa_tests.query;
import std;
import madi;
import madi.bench;
import reisa;

namespace reisa_tests::query_detail {
struct Position {
    float x, y, z;
};
struct Velocity {
    float x, y, z;
};
struct [[=reisa::sparse_set{}]] Burning {
    float seconds;
};
struct [[=reisa::rare{}]] Boss {
    std::uint32_t phase;
};
struct Stunned {};                          // tag: row filter
struct [[=reisa::fragmenting{}]] Player {}; // table: archetype filter
struct Armor {
    float value;
};

template <reisa::layout L>
using World = reisa::world<reisa::schema<reisa::layout_default<L>, Position, Velocity, Burning, Boss, Stunned, Player, Armor>>;

// Brute-force reference: does entity i (spawned by populate) match the rule?
struct shape {
    bool velocity, burning, boss, stunned, player, armor;
};
inline shape shape_of(std::uint32_t i) {
    return {i % 2 == 0, i % 3 == 0, i % 97 == 0, i % 5 < 2, i % 7 == 0, i % 4 == 1};
}

template <class W> std::vector<reisa::entity> populate(W &w, std::uint32_t n) {
    std::vector<reisa::entity> es;
    for (std::uint32_t i = 0; i < n; ++i) {
        const float f = static_cast<float>(i);
        auto e = *w.spawn(Position{f, 0, 0});
        const shape s = shape_of(i);
        if (s.velocity)
            (void)w.insert(e, Velocity{1, 2, 3});
        if (s.burning)
            (void)w.insert(e, Burning{f});
        if (s.boss)
            (void)w.insert(e, Boss{i});
        if (s.stunned)
            (void)w.insert(e, Stunned{});
        if (s.player)
            (void)w.insert(e, Player{});
        if (s.armor)
            (void)w.insert(e, Armor{f});
        es.push_back(e);
    }
    return es;
}

template <reisa::layout L> void chunk_filters() {
    auto w = std::move(*World<L>::open({.capacity = 1u << 16, .max_tables = 64}));
    constexpr std::uint32_t n = 5000;
    auto es = populate(w, n);
    std::uint32_t expected = 0;
    for (std::uint32_t i = 0; i < n; ++i) {
        const shape s = shape_of(i);
        expected += s.velocity && !s.stunned && !s.player;
    }
    auto q = w.template query<reisa::write<Position>, reisa::read<Velocity>, reisa::without<Stunned>, reisa::without<Player>>();
    std::uint32_t rows = 0;
    q.each_chunk([&](auto p, auto v, std::size_t count) {
        for (std::size_t i = 0; i < count; ++i)
            p.y[i] += v.y[i];
        rows += static_cast<std::uint32_t>(count);
    });
    madi::EXPECT!(rows == expected);
    madi::EXPECT!(q.count() == expected);
    std::uint32_t matched = 0;
    q.each_chunk([&](const reisa::entity *ents, auto p, auto v, std::size_t count) {
        for (std::size_t i = 0; i < count; ++i)
            matched += w.template get<Position>(ents[i])->y == p.y[i] && v.y[i] == 2.0f;
    });
    madi::EXPECT!(matched == expected);
    for (std::uint32_t i = 0; i < n; ++i) {
        const shape s = shape_of(i);
        const bool moved = s.velocity && !s.stunned && !s.player;
        madi::EXPECT!(w.template get<Position>(es[i])->y == (moved ? 2.0f : 0.0f));
        madi::EXPECT!(q.contains(es[i]) == moved);
    }
}

template <reisa::layout L> void each_mixed() {
    auto w = std::move(*World<L>::open({.capacity = 1u << 16, .max_tables = 64}));
    constexpr std::uint32_t n = 3000;
    auto es = populate(w, n);
    // Burning (sparse) stunned (tag) entities: write Position, read Burning, see Boss if present.
    std::uint32_t visits = 0, bosses = 0;
    w.template query<reisa::write<Position>, reisa::read<Burning>, reisa::optional<reisa::read<Boss>>, reisa::with<Stunned>>()
        .each([&](reisa::entity e, Position &p, const Burning &b, const Boss *boss) {
            ++visits;
            bosses += boss != nullptr;
            p.z = b.seconds + (boss ? 1000.0f : 0.0f);
            madi::EXPECT!(w.alive(e));
        });
    std::uint32_t expected = 0, expected_bosses = 0;
    for (std::uint32_t i = 0; i < n; ++i) {
        const shape s = shape_of(i);
        const bool hit = s.burning && s.stunned;
        expected += hit;
        expected_bosses += hit && s.boss;
        const float z = hit ? static_cast<float>(i) + (s.boss ? 1000.0f : 0.0f) : 0.0f;
        madi::EXPECT!(w.template get<Position>(es[i])->z == z); // soa/aosoa writes were written back
    }
    madi::EXPECT!(visits == expected);
    madi::EXPECT!(bosses == expected_bosses);
}

template <reisa::layout L> void optional_chunks() {
    auto w = std::move(*World<L>::open({.capacity = 1u << 16, .max_tables = 64}));
    auto es = populate(w, 2000);
    std::uint32_t with_armor = 0, rows = 0;
    w.template query<reisa::read<Position>, reisa::optional<reisa::read<Armor>>>().each_chunk(
        [&](auto p, auto armor, std::size_t count) {
            rows += static_cast<std::uint32_t>(count);
            if (armor)
                for (std::size_t i = 0; i < count; ++i)
                    with_armor += (*armor).value[i] == p.x[i];
        });
    std::uint32_t expected = 0;
    for (std::uint32_t i = 0; i < 2000; ++i)
        expected += shape_of(i).armor;
    madi::EXPECT!(rows == 2000u);
    madi::EXPECT!(with_armor == expected);
}
}

export namespace reisa_tests::query {
using namespace reisa_tests::query_detail;
using reisa::layout;

[[=madi::Suite{"query", "soa: each_chunk with table and row filters"}]] void cf_soa() { chunk_filters<layout::soa>(); }
[[=madi::Suite{"query", "aos: each_chunk with table and row filters"}]] void cf_aos() { chunk_filters<layout::aos>(); }
[[=madi::Suite{"query", "aosoa: each_chunk with table and row filters"}]] void cf_aosoa() { chunk_filters<layout::aosoa>(); }
[[=madi::Suite{"query", "soa: joins backends in each, writes back"}]] void em_soa() { each_mixed<layout::soa>(); }
[[=madi::Suite{"query", "aos: joins backends in each, writes back"}]] void em_aos() { each_mixed<layout::aos>(); }
[[=madi::Suite{"query", "aosoa: joins backends in each, writes back"}]] void em_aosoa() { each_mixed<layout::aosoa>(); }
[[=madi::Suite{"query", "soa: optional chunk terms"}]] void oc_soa() { optional_chunks<layout::soa>(); }
[[=madi::Suite{"query", "aosoa: optional chunk terms"}]] void oc_aosoa() { optional_chunks<layout::aosoa>(); }

[[=madi::Suite{"query", "the match cache picks up tables created later"}]] void cache_refresh() {
    auto w = std::move(*World<layout::aos>::open({.capacity = 1024, .max_tables = 64}));
    auto q = w.query<reisa::read<Position>>();
    (void)w.spawn(Position{});
    madi::EXPECT!(q.count() == 1u);
    (void)w.spawn(Position{}, Armor{});          // a new table after the first refresh
    (void)w.spawn(Position{}, Velocity{}, Armor{}); // and another
    madi::EXPECT!(q.count() == 3u);
    // The same masks share one slot.
    auto again = w.query<reisa::read<Position>>();
    madi::EXPECT!(again.count() == 3u);
}

[[=madi::Suite{"query", "a full query cache falls back to scanning"}]] void cache_full() {
    auto w = std::move(*World<layout::aos>::open({.capacity = 1024, .max_tables = 64, .max_queries = 1}));
    (void)w.spawn(Position{}, Velocity{});
    madi::EXPECT!(w.query<reisa::read<Position>>().count() == 1u);   // takes the only slot
    madi::EXPECT!(w.query<reisa::read<Velocity>>().count() == 1u);   // no slot: scans
}

[[=madi::Suite{"query", "query iteration does not allocate"}]] void no_allocation() {
    auto w = std::move(*World<layout::aos>::open({.capacity = 1u << 16, .max_tables = 64}));
    (void)populate(w, 10'000);
    auto q = w.query<reisa::write<Position>, reisa::read<Velocity>, reisa::without<Stunned>>();
    (void)q.count(); // the first call refreshes the match list
    auto measured = madi::bench::count([&] {
        q.each_chunk([](auto p, auto v, std::size_t n) {
            for (std::size_t i = 0; i < n; ++i)
                p.x[i] += v.x[i];
        });
        q.each([](Position &p, const Velocity &v) { p.y += v.y; });
        (void)w.query<reisa::read<Burning>, reisa::with<Stunned>>().count();
    });
    madi::REQUIRE!(measured.has_value());
    madi::EXPECT!(measured->allocations_tracked);
    madi::EXPECT!(measured->allocations == 0u);
}

template <reisa::layout L> void filter_paths() {
    auto w = std::move(*World<L>::open({.capacity = 1u << 16, .max_tables = 64}));
    constexpr std::uint32_t n = 5000;
    auto es = populate(w, n);
    auto visit_runs = [&](auto q) {
        q.each_chunk([](auto p, std::size_t count) {
            for (std::size_t i = 0; i < count; ++i)
                p.y[i] += 1.0f;
        });
    };
    visit_runs(w.template query<reisa::write<Position>, reisa::without<Stunned>>());                       // gather path
    visit_runs(w.template query<reisa::write<Position>, reisa::with<Stunned>, reisa::without<Burning>>()); // scalar path
    for (std::uint32_t i = 0; i < n; ++i) {
        const shape s = shape_of(i);
        const float want = (!s.stunned ? 1.0f : 0.0f) + (s.stunned && !s.burning ? 1.0f : 0.0f);
        madi::EXPECT!(w.template get<Position>(es[i])->y == want);
    }
    if constexpr (L != layout::aosoa) {
        auto scratch = reisa::mask_scratch::open();
        madi::REQUIRE!(scratch.has_value());
        std::uint32_t rows = 0, passing = 0;
        w.template query<reisa::write<Position>, reisa::without<Stunned>>().each_chunk_masked(**scratch,
            [&](auto p, std::size_t count, std::span<const std::uint8_t> pass) {
                madi::EXPECT!(pass.size() == count);
                for (std::size_t i = 0; i < count; ++i) {
                    madi::EXPECT!(pass[i] <= 1u);
                    p.z[i] += pass[i] ? 1.0f : 0.0f;
                    passing += pass[i];
                }
                rows += static_cast<std::uint32_t>(count);
            });
        madi::EXPECT!(rows == n); // every row of every matching table is shown
        std::uint32_t expected = 0;
        for (std::uint32_t i = 0; i < n; ++i) {
            const bool hit = !shape_of(i).stunned;
            expected += hit;
            madi::EXPECT!(w.template get<Position>(es[i])->z == (hit ? 1.0f : 0.0f));
        }
        madi::EXPECT!(passing == expected);
    }
}
[[=madi::Suite{"query", "soa: filter runs and each_chunk_masked"}]] void fp_soa() { filter_paths<layout::soa>(); }
[[=madi::Suite{"query", "aos: filter runs and each_chunk_masked"}]] void fp_aos() { filter_paths<layout::aos>(); }
[[=madi::Suite{"query", "aosoa: filter runs at block edges"}]] void fp_aosoa() { filter_paths<layout::aosoa>(); }

// query::at and query::each_of: one lookup per handle, the same arguments as each(),
// errors as values; each_of skips dead and non-matching handles and visits the rest in list order.
template <reisa::layout L> void at_and_each_of() {
    auto w = std::move(*World<L>::open({.capacity = 1u << 16, .max_tables = 64}));
    constexpr std::uint32_t n = 4000;
    auto es = populate(w, n);
    const reisa::entity dead = es[10];
    madi::REQUIRE!(w.destroy(dead).has_value());
    std::vector<reisa::entity> order;
    for (std::uint32_t k = 0; k < n; ++k)
        order.push_back(es[(std::uint64_t{k} * 2654435761u) % n]); // odd and not a multiple of 5: a permutation of 0..3999
    auto q = w.template query<reisa::write<Position>, reisa::read<Velocity>, reisa::optional<reisa::read<Burning>>,
                              reisa::without<Stunned>>();
    std::uint32_t expected = 0;
    for (std::uint32_t i = 0; i < n; ++i) {
        const shape s = shape_of(i);
        const bool hit = i != 10 && s.velocity && !s.stunned;
        expected += hit;
        auto r = q.at(es[i], [&](reisa::entity e, Position &p, const Velocity &v, const Burning *b) {
            madi::EXPECT!(e == es[i]);
            p.y = v.z + (b ? b->seconds : 0.0f);
        });
        if (i == 10)
            madi::EXPECT!(!r.has_value() && r.error() == reisa::error::entity_dead);
        else if (hit)
            madi::EXPECT!(r.has_value());
        else
            madi::EXPECT!(!r.has_value() && r.error() == reisa::error::component_missing);
    }
    std::uint32_t visits = 0;
    const std::uint32_t ran = q.each_of(order, [&](Position &p, const Velocity &, const Burning *) {
        p.z += 1.0f;
        ++visits;
    });
    madi::EXPECT!(ran == expected && visits == expected);
    for (std::uint32_t i = 0; i < n; ++i) {
        if (i == 10)
            continue;
        const shape s = shape_of(i);
        const bool hit = s.velocity && !s.stunned;
        const Position p = *w.template get<Position>(es[i]);
        madi::EXPECT!(p.y == (hit ? 3.0f + (s.burning ? static_cast<float>(i) : 0.0f) : 0.0f));
        madi::EXPECT!(p.z == (hit ? 1.0f : 0.0f));
    }
    auto measured = madi::bench::count([&] {
        (void)q.each_of(order, [](Position &p, const Velocity &v, const Burning *) { p.x += v.x; });
        for (reisa::entity e : order)
            (void)q.at(e, [](Position &p, const Velocity &, const Burning *) { p.x -= 1.0f; });
    });
    madi::REQUIRE!(measured.has_value());
    madi::EXPECT!(measured->allocations_tracked);
    madi::EXPECT!(measured->allocations == 0u);
}
[[=madi::Suite{"query", "soa: at and each_of"}]] void at_soa() { at_and_each_of<layout::soa>(); }
[[=madi::Suite{"query", "aos: at and each_of"}]] void at_aos() { at_and_each_of<layout::aos>(); }
[[=madi::Suite{"query", "aosoa: at and each_of"}]] void at_aosoa() { at_and_each_of<layout::aosoa>(); }

[[=madi::Suite{"query", "each! lowers a declared term list"}]] void each_macro() {
    auto w = std::move(*World<layout::soa>::open({.capacity = 1u << 16, .max_tables = 64}));
    constexpr std::uint32_t n = 3000;
    auto es = populate(w, n);
    std::uint32_t visits = 0;
    reisa::each!(w, (reisa::write<Position> p, reisa::read<Velocity> v, reisa::optional<reisa::read<Burning>> b,
                     reisa::without<Stunned>),
                 {
                     p.y = v.z + (b ? 100.0f : 0.0f);
                     ++visits;
                 });
    std::uint32_t expected = 0;
    for (std::uint32_t i = 0; i < n; ++i) {
        const shape s = shape_of(i);
        const bool hit = s.velocity && !s.stunned;
        expected += hit;
        madi::EXPECT!(w.get<Position>(es[i])->y == (hit ? 3.0f + (s.burning ? 100.0f : 0.0f) : 0.0f));
    }
    madi::EXPECT!(visits == expected);
}
[[=madi::Suite{"query","nested masks preserve a full 65536 row chunk and partial tail"}]]
void nested_masks() {
    auto w = std::move(*World<layout::soa>::open({.capacity=65537,.max_tables=4,.chunk_bytes=2u<<20}));
    auto failed=[] {
        madi::bench::fail_nothrow fail(1);
        // Keep the allocation observable even when only the error is inspected.
        auto scratch = reisa::mask_scratch::open();
        if (scratch)
            madi::bench::do_not_optimize!(scratch->get());
        return scratch;
    }();
    madi::EXPECT!(!failed && failed.error()==reisa::error::reserve_failed);
    auto a=reisa::mask_scratch::open(), b=reisa::mask_scratch::open();
    madi::REQUIRE!(a && b);
    for (unsigned i=0;i<65537;++i) {
        auto e=w.spawn(Position{});
        madi::REQUIRE!(e.has_value());
        if (i==0) madi::REQUIRE!(w.insert(*e,Stunned{}).has_value());
    }
    bool ok=true;
    unsigned calls=0;
    auto count=madi::bench::count([&]{
        w.query<reisa::read<Position>,reisa::without<Stunned>>().each_chunk_masked(**a,
            [&](auto,std::size_t n,std::span<const std::uint8_t> pass) {
                ok &= n==(calls==0 ? 65536u : 1u);
                w.query<reisa::read<Position>,reisa::with<Stunned>>().each_chunk_masked(**b,
                    [&](auto,std::size_t,std::span<const std::uint8_t> inner) { ok &= inner.back()==0; });
                ok &= pass[0]==(calls!=0) && pass.back()==1;
                ++calls;
            });
    });
    madi::EXPECT!(count && !count->allocations && calls==2 && ok);
}
}
