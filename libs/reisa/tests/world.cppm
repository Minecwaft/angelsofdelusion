export module reisa_tests.world;
import std;
import madi;
import madi.bench;
import reisa;

namespace reisa_tests::world_detail {
struct Position {
    float x, y, z;
    constexpr bool operator==(const Position &) const = default;
};
struct Velocity {
    float x, y, z;
    constexpr bool operator==(const Velocity &) const = default;
};
struct Health {
    std::int32_t current, max;
    constexpr bool operator==(const Health &) const = default;
};
struct Frozen {};
struct [[=reisa::aos{}]] Name {
    std::array<char, 16> text;
};

template <reisa::layout L>
using World = reisa::world<reisa::schema<reisa::layout_default<L>, Position, Velocity, Health, Frozen, Name>>;

template <reisa::layout L> World<L> open_world(std::uint32_t capacity = 4096) {
    return std::move(*World<L>::open({.capacity = capacity, .max_tables = 64}));
}

template <reisa::layout L> void spawn_get_set() {
    auto w = open_world<L>();
    auto e = w.spawn(Position{1, 2, 3}, Velocity{4, 5, 6});
    madi::REQUIRE!(e.has_value());
    madi::EXPECT!(w.template has<Position>(*e) && w.template has<Velocity>(*e) && !w.template has<Health>(*e));
    madi::REQUIRE_MATCH!(w.template get<Position>(*e), {.value: Position{1, 2, 3}});
    madi::REQUIRE_MATCH!(w.template get<Health>(*e), {.error: reisa::error::component_missing});
    madi::REQUIRE_MATCH!(w.set(*e, Position{7, 8, 9}), {.value});
    madi::REQUIRE_MATCH!(w.template get<Position>(*e), {.value: Position{7, 8, 9}});
    madi::REQUIRE_MATCH!(w.template patch<Velocity>(*e, [](Velocity &v) { v.y *= 2; }), {.value});
    madi::REQUIRE_MATCH!(w.template get<Velocity>(*e), {.value: Velocity{4, 10, 6}});
}

template <reisa::layout L> void moves_keep_values() {
    auto w = open_world<L>(1u << 16);
    std::vector<reisa::entity> es;
    for (std::uint32_t i = 0; i < 5000; ++i) {
        const float f = static_cast<float>(i);
        es.push_back(*w.spawn(Position{f, f + 1, f + 2}, Velocity{-f, 0, f}));
    }
    for (std::uint32_t i = 0; i < 5000; i += 3)
        madi::REQUIRE_MATCH!(w.insert(es[i], Health{static_cast<std::int32_t>(i), 100}), {.value});
    for (std::uint32_t i = 0; i < 5000; i += 7)
        madi::REQUIRE_MATCH!(w.template remove<Velocity>(es[i]), {.value});
    for (std::uint32_t i = 0; i < 5000; i += 11)
        madi::REQUIRE_MATCH!(w.destroy(es[i]), {.value});
    for (std::uint32_t i = 0; i < 5000; ++i) {
        const float f = static_cast<float>(i);
        if (i % 11 == 0) {
            madi::EXPECT!(!w.alive(es[i]));
            continue;
        }
        madi::EXPECT!(w.template get<Position>(es[i]) == reisa::result<Position>{Position{f, f + 1, f + 2}});
        madi::EXPECT!(w.template has<Velocity>(es[i]) == (i % 7 != 0));
        if (i % 7 != 0)
            madi::EXPECT!(w.template get<Velocity>(es[i]) == reisa::result<Velocity>{Velocity{-f, 0, f}});
        madi::EXPECT!(w.template has<Health>(es[i]) == (i % 3 == 0));
        if (i % 3 == 0)
            madi::EXPECT!(w.template get<Health>(es[i]) == reisa::result<Health>{Health{static_cast<std::int32_t>(i), 100}});
    }
}

template <reisa::layout L> void each_chunk_visits_matching_rows() {
    auto w = open_world<L>(1u << 16);
    for (std::uint32_t i = 0; i < 3000; ++i) {
        const float f = static_cast<float>(i);
        if (i % 2 == 0)
            (void)w.spawn(Position{f, 0, 0}, Velocity{1, 2, 3});
        else
            (void)w.spawn(Position{f, 0, 0}, Velocity{1, 2, 3}, Health{1, 1});
    }
    (void)w.spawn(Position{0, 0, 0}); // no Velocity: not visited
    std::size_t rows = 0;
    w.template each_chunk<reisa::write<Position>, reisa::read<Velocity>>([&](auto p, auto v, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) {
            p.x[i] += v.x[i];
            p.y[i] += v.y[i];
            p.z[i] += v.z[i];
        }
        rows += n;
    });
    madi::EXPECT!(rows == 3000u);
    double sum = 0;
    w.template each_chunk<reisa::read<Position>, reisa::read<Velocity>>([&](auto p, auto, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i)
            sum += p.x[i] - p.y[i] / 2 + p.z[i];
    });
    madi::EXPECT!(sum == 3000.0 * 2999.0 / 2.0 + 3000.0 * 3.0);
}
}

export namespace reisa_tests::world {
using namespace reisa_tests::world_detail;
[[=madi::Suite{"world", "soa: spawn, get, set, patch"}]] void sgs_soa() { spawn_get_set<reisa::layout::soa>(); }
[[=madi::Suite{"world", "aos: spawn, get, set, patch"}]] void sgs_aos() { spawn_get_set<reisa::layout::aos>(); }
[[=madi::Suite{"world", "aosoa: spawn, get, set, patch"}]] void sgs_aosoa() { spawn_get_set<reisa::layout::aosoa>(); }
[[=madi::Suite{"world", "soa: row moves keep values"}]] void moves_soa() { moves_keep_values<reisa::layout::soa>(); }
[[=madi::Suite{"world", "aos: row moves keep values"}]] void moves_aos() { moves_keep_values<reisa::layout::aos>(); }
[[=madi::Suite{"world", "aosoa: row moves keep values"}]] void moves_aosoa() { moves_keep_values<reisa::layout::aosoa>(); }
[[=madi::Suite{"world", "soa: each_chunk visits matching rows"}]] void each_soa() { each_chunk_visits_matching_rows<reisa::layout::soa>(); }
[[=madi::Suite{"world", "aos: each_chunk visits matching rows"}]] void each_aos() { each_chunk_visits_matching_rows<reisa::layout::aos>(); }
[[=madi::Suite{"world", "aosoa: each_chunk visits matching rows"}]] void each_aosoa() { each_chunk_visits_matching_rows<reisa::layout::aosoa>(); }

[[=madi::Suite{"world", "insert, remove and destroy report misuse"}]] void misuse() {
    auto w = open_world<reisa::layout::soa>();
    auto e = w.spawn(Position{});
    madi::REQUIRE!(e.has_value());
    madi::REQUIRE_MATCH!(w.insert(*e, Position{}), {.error: reisa::error::already_present});
    madi::REQUIRE_MATCH!(w.remove<Velocity>(*e), {.error: reisa::error::component_missing});
    madi::REQUIRE_MATCH!(w.destroy(*e), {.value});
    madi::REQUIRE_MATCH!(w.destroy(*e), {.error: reisa::error::entity_dead});
    madi::REQUIRE_MATCH!(w.get<Position>(*e), {.error: reisa::error::entity_dead});
    madi::REQUIRE_MATCH!(w.insert(*e, Health{}), {.error: reisa::error::entity_dead});
}

[[=madi::Suite{"world", "tags and aos components"}]] void tags_and_aos() {
    auto w = open_world<reisa::layout::soa>();
    Name n{};
    n.text[0] = 'r';
    auto e = w.spawn(Frozen{}, n);
    madi::REQUIRE!(e.has_value());
    madi::EXPECT!(w.has<Frozen>(*e));
    auto name = w.get<Name>(*e);
    madi::REQUIRE!(name.has_value());
    madi::EXPECT!(name->text[0] == 'r');
    madi::EXPECT!(World<reisa::layout::soa>::info_of<Name>.kind == reisa::layout::aos);
    madi::EXPECT!(World<reisa::layout::soa>::info_of<Frozen>.empty);
}

[[=madi::Suite{"world", "the archetype limit is an error, not a fault"}]] void table_limit() {
    auto w = std::move(*World<reisa::layout::soa>::open({.capacity = 64, .max_tables = 2}));
    madi::REQUIRE!(w.spawn(Position{}).has_value());                   // table 1
    madi::REQUIRE_MATCH!(w.spawn(Velocity{}), {.error: reisa::error::capacity_exhausted});
    madi::EXPECT!(w.size() == 1u);
}

[[=madi::Suite{"world", "spawn and moves do not allocate"}]] void no_allocation() {
    auto w = open_world<reisa::layout::soa>(1u << 16);
    auto measured = madi::bench::count([&] {
        for (std::uint32_t i = 0; i < 10'000; ++i) {
            auto e = w.spawn(Position{}, Velocity{});
            (void)w.insert(*e, Health{});
            (void)w.remove<Velocity>(*e);
            if (i % 2)
                (void)w.destroy(*e);
        }
    });
    madi::REQUIRE!(measured.has_value());
    madi::EXPECT!(measured->allocations_tracked);
    madi::EXPECT!(measured->allocations == 0u);
}

[[=madi::Suite{"world", "clear: old handles stay dead"}]] void clear_world() {
    auto w = open_world<reisa::layout::aos>();
    std::vector<reisa::entity> old;
    for (int i = 0; i < 300; ++i)
        old.push_back(*w.spawn(Position{float(i), 0, 0}, Health{i, i}));
    (void)w.insert(old[3], Frozen{});
    madi::REQUIRE!(w.clear());
    madi::EXPECT!(w.size() == 0u && w.query<reisa::read<Position>>().count() == 0u);
    bool dead = true;
    for (auto e : old)
        dead &= !w.alive(e) && !w.has<Position>(e);
    madi::EXPECT!(dead);
    madi::REQUIRE_MATCH!(w.get<Position>(old[0]), {.error: reisa::error::entity_dead});
    auto e = *w.spawn(Position{5, 5, 5});
    madi::EXPECT!(e.index() == old[0].index() && e != old[0]);
    madi::EXPECT!(!w.has<Frozen>(e) && !w.has<Health>(e));
    madi::REQUIRE_MATCH!(w.get<Position>(e), {.value: Position{5, 5, 5}});
}
}
