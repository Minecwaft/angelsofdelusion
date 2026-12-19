export module reisa_tests.entities;
import std;
import madi;
import madi.bench;
import reisa;

namespace {
reisa::entity_pool open(std::uint32_t capacity, std::uint32_t limit = reisa::entity::max_generation) {
    auto p = reisa::entity_pool::open({.capacity = capacity, .generation_limit = limit});
    return std::move(*p);
}
}

export namespace reisa_tests::entities {
[[=madi::Suite{"entities", "handle layout"}, =madi::constant]] constexpr void layout() {
    constexpr auto e = reisa::entity::make(0x1234'5678u, 0xABCDEFu, reisa::entity_kind::pair);
    madi::EXPECT!(e.index() == 0x1234'5678u);
    madi::EXPECT!(e.generation() == 0xABCDEFu);
    madi::EXPECT!(e.kind() == reisa::entity_kind::pair);
    madi::EXPECT!(reisa::entity{}.is_null());
    madi::EXPECT!(reisa::entity{} == reisa::entity::null());
}

[[=madi::Suite{"entities", "assign_image checks the pool invariants"}]] void assign_image_invariants() {
    constexpr std::uint32_t alive = 0x8000'0000u;
    const std::array<std::uint32_t, 3> slots{alive | 1u, 2u, 1u};
    auto pool = open(8);
    const std::array<std::uint32_t, 2> free{1, 2};
    madi::EXPECT!(pool.assign_image(slots, free, std::array<std::uint32_t, 4>{3, 1, 2, 0}).has_value());
    madi::EXPECT!(pool.alive(reisa::entity::make(0, 1)));
    auto next = pool.create();
    madi::REQUIRE!(next.has_value());
    madi::EXPECT!(next->index() == 1u);
    // live + free + retired must equal the issued slots.
    madi::EXPECT_MATCH!(open(8).assign_image(slots, free, std::array<std::uint32_t, 4>{3, 1, 1, 0}),
                        {.error: reisa::error::invalid_argument});
    // The live count must match the alive words.
    madi::EXPECT_MATCH!(open(8).assign_image(slots, free, std::array<std::uint32_t, 4>{3, 2, 1, 0}),
                        {.error: reisa::error::invalid_argument});
    // A queued slot must be dead.
    const std::array<std::uint32_t, 2> queued_live{0, 2};
    madi::EXPECT_MATCH!(open(8).assign_image(slots, queued_live, std::array<std::uint32_t, 4>{3, 1, 2, 0}),
                        {.error: reisa::error::invalid_argument});
    // A slot queued twice would be issued twice.
    const std::array<std::uint32_t, 2> twice{1, 1};
    madi::EXPECT_MATCH!(open(8).assign_image(slots, twice, std::array<std::uint32_t, 4>{3, 1, 2, 0}),
                        {.error: reisa::error::invalid_argument});
}

[[=madi::Suite{"entities", "create, alive, destroy"}]] void lifecycle() {
    auto pool = open(16);
    auto a = pool.create();
    madi::REQUIRE!(a.has_value());
    madi::EXPECT!(pool.alive(*a));
    madi::EXPECT!(a->generation() == 1u);
    // Preserve the live index and generation while corrupting only the kind byte.
    for (unsigned kind : {1u, 2u, 3u, 4u, 255u}) {
        const reisa::entity foreign{a->bits | (std::uint64_t{kind} << 56)};
        madi::EXPECT!(!pool.alive(foreign));
        madi::REQUIRE_MATCH!(pool.destroy(foreign), {.error: reisa::error::entity_dead});
    }
    madi::EXPECT!(pool.alive(*a));
    madi::EXPECT!(pool.size() == 1u);
    madi::REQUIRE_MATCH!(pool.destroy(*a), {.value});
    madi::EXPECT!(!pool.alive(*a));
    madi::REQUIRE_MATCH!(pool.destroy(*a), {.error: reisa::error::entity_dead});
    madi::EXPECT!(!pool.alive(reisa::entity{}));
    madi::EXPECT!(pool.size() == 0u);
}

[[=madi::Suite{"entities", "freed slots are reused in FIFO order with a new generation"}]] void fifo() {
    auto pool = open(8);
    std::array<reisa::entity, 4> es{};
    madi::REQUIRE_MATCH!(pool.create_n(es), {.value});
    (void)pool.destroy(es[2]);
    (void)pool.destroy(es[0]);
    auto x = pool.create();
    auto y = pool.create();
    madi::REQUIRE!(x.has_value() && y.has_value());
    madi::EXPECT!(x->index() == 2u && x->generation() == 2u);
    madi::EXPECT!(y->index() == 0u && y->generation() == 2u);
    madi::EXPECT!(!pool.alive(es[0]) && !pool.alive(es[2]));
    madi::EXPECT!(pool.alive(*x) && pool.alive(*y));
}

[[=madi::Suite{"entities", "clear never revives a handle"}]] void clear_keeps_generations() {
    auto pool = open(4);
    auto a = pool.create();
    madi::REQUIRE!(a.has_value());
    pool.clear();
    madi::EXPECT!(pool.size() == 0u);
    auto b = pool.create();
    madi::REQUIRE!(b.has_value());
    madi::EXPECT!(b->index() == a->index());
    madi::EXPECT!(b->generation() != a->generation());
    madi::EXPECT!(!pool.alive(*a));
    madi::EXPECT!(pool.alive(*b));
}

[[=madi::Suite{"entities", "a saturated slot is retired, never reused"}]] void retirement() {
    auto pool = open(2, 3);
    std::vector<reisa::entity> seen;
    for (int k = 0; k < 3; ++k) {
        auto e = pool.create();
        madi::REQUIRE!(e.has_value());
        madi::EXPECT!(e->index() == 0u);
        seen.push_back(*e);
        (void)pool.destroy(*e);
    }
    madi::EXPECT!(pool.retired() == 1u);
    auto e = pool.create();
    madi::REQUIRE!(e.has_value());
    madi::EXPECT!(e->index() == 1u);
    for (auto old : seen)
        madi::EXPECT!(!pool.alive(old));
}

[[=madi::Suite{"entities", "capacity is exhausted cleanly; create_n is all or nothing"}]] void capacity() {
    auto pool = open(3);
    std::array<reisa::entity, 4> four{};
    madi::REQUIRE_MATCH!(pool.create_n(four), {.error: reisa::error::capacity_exhausted});
    madi::EXPECT!(pool.size() == 0u);
    std::array<reisa::entity, 3> three{};
    madi::REQUIRE_MATCH!(pool.create_n(three), {.value});
    madi::REQUIRE_MATCH!(pool.create(), {.error: reisa::error::capacity_exhausted});
    madi::EXPECT!(pool.destroy_n(three) == 0u);
    madi::EXPECT!(pool.destroy_n(three) == 3u); // all stale now
}

[[=madi::Suite{"entities", "open rejects bad options"}]] void bad_options() {
    madi::REQUIRE_MATCH!(reisa::entity_pool::open({.capacity = 0}), {.error: reisa::error::invalid_argument});
    madi::REQUIRE_MATCH!(reisa::entity_pool::open({.capacity = 8, .generation_limit = 0}),
                         {.error: reisa::error::invalid_argument});
}

[[=madi::Suite{"entities", "randomized create/destroy matches a reference model"}]] void model() {
    auto pool = open(1024, 50);
    std::vector<reisa::entity> live, dead;
    std::mt19937_64 rng{0x5eed};
    for (int step = 0; step < 200'000; ++step) {
        if (live.empty() || (rng() % 3 != 0 && live.size() < 1000)) {
            auto e = pool.create();
            if (!e) {
                madi::EXPECT!(e.error() == reisa::error::capacity_exhausted);
                continue;
            }
            madi::EXPECT!(!std::ranges::contains(live, *e));
            live.push_back(*e);
        } else {
            const std::size_t k = rng() % live.size();
            madi::REQUIRE_MATCH!(pool.destroy(live[k]), {.value});
            dead.push_back(live[k]);
            live[k] = live.back();
            live.pop_back();
        }
    }
    madi::EXPECT!(pool.size() == live.size());
    for (auto e : live)
        madi::EXPECT!(pool.alive(e));
    for (auto e : dead)
        madi::EXPECT!(!pool.alive(e));
}

[[=madi::Suite{"entities", "create and destroy do not allocate"}]] void no_allocation() {
    auto pool = open(1u << 16);
    std::array<reisa::entity, 1024> batch{};
    madi::EXPECT_EFFECTS!(pool.create(), madi::forbid{madi::allocate});
    madi::EXPECT_EFFECTS!(pool.destroy(batch[0]), madi::forbid{madi::allocate});
    auto measured = madi::bench::count([&] {
        for (int round = 0; round < 64; ++round) {
            (void)pool.create_n(batch);
            (void)pool.destroy_n(batch);
        }
    });
    madi::REQUIRE!(measured.has_value());
    madi::EXPECT!(measured->allocations_tracked);
    madi::EXPECT!(measured->allocations == 0u);
}
}
