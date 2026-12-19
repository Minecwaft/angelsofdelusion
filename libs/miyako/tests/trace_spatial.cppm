export module miyako_tests.trace_spatial;
import std;
import ibuki;
import reisa;
import hoshino;
import miyako.ecs;
import madi.bench;
import madi;

export namespace miyako::tests {
[[=madi::Suite{"trace_spatial", "decision traces, SpatialHashGrid, and zero-alloc A*"}]]
void trace_spatial_and_pathfinding();
}

module :private;
namespace miyako::tests::sp {

consteval bool test_constexpr_astar() {
    ibuki::GridPathfinder<8, 8> pf{};
    pf.set_blocked(3, 0);
    pf.set_blocked(3, 1);
    pf.set_blocked(3, 2);
    pf.set_blocked(3, 3);
    std::array<ibuki::GridCoord, 64> out{};
    const auto len = pf.find_path({0, 1}, {5, 1}, out);
    if (!len.has_value()) return false;
    return out[0] == ibuki::GridCoord{0, 1} && out[*len - 1u] == ibuki::GridCoord{5, 1} && *len > 6u;
}
static_assert(test_constexpr_astar());

static_assert([] consteval {
    using Entry = ibuki::GridPathfinder<3, 2>::HeapEntry;
    hoshino::binary_heap<Entry, std::less<>, 6> heap;
    for (Entry e : {Entry{2,0}, Entry{3,2}, Entry{3,1}, Entry{5,2}, Entry{4,3}, Entry{7,1}}) (void)heap.push(e);
    if (!heap.full()) return false;
    constexpr unsigned best[]{2,3,3,4};
    heap.retain([&](Entry e) { return e.index() != 0 && best[e.index()] == e.cost(); });
    if (heap.size() != 3) return false;
    for (unsigned expected : {1u,2u,3u})
        if (heap.pop().index() != expected) return false;
    return heap.empty();
}());

struct ring_sink {
    std::array<miyako::trace_event, 16> entries{};
    std::uint64_t total = 0;
    void on_trace(const miyako::trace_event &e) noexcept { entries[total++ % entries.size()] = e; }
};
}

namespace miyako::tests {

void trace_spatial_and_pathfinding() {
    sp::ring_sink sink;
    const auto trace = miyako::trace_ref::bind(sink);
    auto traced = madi::bench::count([&] {
        for (std::uint32_t i = 0; i < 24u; ++i) {
            miyako::record_decision_trace(trace, reisa::entity::make(i, 1u), i, 0u, 1u,
                                          miyako::TransitionReason::condition, 1u, 0.75f);
        }
        miyako::record_decision_trace({}, reisa::entity::make(99u, 1u), 99u, 0u, 1u,
                                      miyako::TransitionReason::condition); // a null trace_ref is a no-op
    });
    madi::REQUIRE!(traced.has_value());
    madi::EXPECT!(traced->allocations == 0u);
    madi::EXPECT!(sink.total == 24u);
    madi::EXPECT!(sink.entries[24u % 16u].tick == 8u); // the oldest surviving entry
    madi::EXPECT!(sink.entries[0].score == 0.75f && sink.entries[0].trigger_mask == 1u);

    auto grid = std::move(*ibuki::SpatialHashGrid<reisa::entity, 256, 128>::open(4.0f));
    std::uint32_t nearby = 0u;
    auto spatial = madi::bench::count([&] {
        madi::EXPECT!(grid.insert(reisa::entity::make(1u, 1u), 1.0f, 1.0f));
        madi::EXPECT!(grid.insert(reisa::entity::make(2u, 1u), 2.5f, 2.0f));
        madi::EXPECT!(grid.insert(reisa::entity::make(3u, 1u), 20.0f, 20.0f));
        madi::EXPECT!(grid.query_radius(1.5f, 1.5f, 2.0f, [&](reisa::entity, float, float, float) {
            ++nearby;
        }).has_value());
    });
    madi::REQUIRE!(spatial.has_value());
    madi::EXPECT!(spatial->allocations == 0u);
    madi::EXPECT!(nearby == 2u);

    auto collisions = std::move(*ibuki::SpatialHashGrid<reisa::entity, 3, 1>::open(1.0f));
    for (unsigned i = 0; i < 3; ++i)
        madi::REQUIRE!(collisions.insert(reisa::entity::make(i, 7), float(i) - 1.0f, 0.0f));
    std::array<unsigned, 3> visits{};
    madi::EXPECT!(collisions.query_radius(0, 0, 1, [&](reisa::entity e, float, float, float) {
        ++visits[e.index()];
    }).has_value());
    madi::EXPECT!(visits[0] == 1 && visits[1] == 1 && visits[2] == 1);

    // Wrap the probe from the last index to zero. Compare the full
    // handle, including generations, across a clear and a forced epoch wrap.
    for (unsigned pass = 0; pass < 3; ++pass) {
        if (pass == 2) collisions.epoch = std::numeric_limits<std::uint32_t>::max() - 2;
        collisions.clear();
        madi::REQUIRE!(collisions.insert(reisa::entity::make(5, 1), 0, 0));
        madi::REQUIRE!(collisions.insert(reisa::entity::make(11, 1), 0, 0));
        madi::EXPECT!(!collisions.insert(reisa::entity::make(11, 1), 1, 1));
        madi::REQUIRE!(collisions.insert(reisa::entity::make(5, 2), 1, 1));
    }

    const auto inf = std::numeric_limits<float>::infinity();
    madi::EXPECT!(!decltype(grid)::open(inf));
    madi::EXPECT!(!grid.insert(reisa::entity::make(7, 1), inf, 0));
    madi::EXPECT!(!grid.insert(reisa::entity::make(1, 1), 20, 20));
    auto count_hit = [&](auto, float, float, float) { ++nearby; };
    madi::EXPECT!(!grid.query_radius(0, 0, -1, count_hit));
    madi::EXPECT!(!grid.query_radius(0, inf, 1, count_hit));
    madi::REQUIRE!(grid.query_radius(0, 0, std::numeric_limits<float>::max(), count_hit).has_value());
    madi::EXPECT!(nearby == 5u);

    grid.clear();
    nearby = 0;
    madi::REQUIRE!(grid.query_radius(0, 0, 1, count_hit).has_value());
    madi::EXPECT!(!grid.query_radius(0, 0, inf, count_hit));
    madi::EXPECT!(!grid.query_radius(std::numeric_limits<float>::quiet_NaN(), 0, 1, count_hit));
    madi::REQUIRE!(grid.insert(reisa::entity::make(1, 2), -4, -4));
    madi::REQUIRE!(grid.query_radius(1, 1, 1, count_hit).has_value());
    madi::EXPECT!(nearby == 0u);
    madi::REQUIRE!(grid.query_radius(-4, -4, 0, count_hit).has_value());
    madi::EXPECT!(nearby == 1u);
    auto wide = std::move(*ibuki::SpatialHashGrid<reisa::entity, 4,1>::open(1.0f));
    madi::REQUIRE!(wide.insert(reisa::entity::make(0, 1), -2147483648.0f, -2147483648.0f));
    madi::REQUIRE!(wide.insert(reisa::entity::make(1, 1), 2147483520.0f, 2147483520.0f));
    madi::EXPECT!(!wide.insert(reisa::entity::make(2, 1), 2147483648.0f, 0));
    madi::REQUIRE!(wide.query_radius(0, 0, std::numeric_limits<float>::max(), count_hit).has_value());
    madi::EXPECT!(nearby == 3u);

    // Non-power-of-two cell widths and heavy hash collisions. A query
    // must visit exactly the same handles as the double-distance oracle.
    auto mixed = std::move(*ibuki::SpatialHashGrid<reisa::entity, 96, 4>::open(0.3f));
    for (unsigned round = 0; round < 3; ++round) {
        mixed.clear();
        std::array<float,96> xs{}, ys{};
        for (unsigned i = 0; i < xs.size(); ++i) {
            xs[i] = float(int(i * 23 % 41) - 20) * 0.15f + round * 10;
            ys[i] = float(int(i * 17 % 37) - 18) * 0.15f - round * 10;
            madi::REQUIRE!(mixed.insert(reisa::entity::make(i, 1), xs[i], ys[i]));
        }
        for (float radius : {0.0f, 0.3f, 0.75f, 2.0f, 1000.0f}) {
            for (unsigned q = 0; q < xs.size(); q += 7) {
                std::array<unsigned,96> hits{};
                madi::REQUIRE!(mixed.query_radius(xs[q], ys[q], radius,
                    [&](reisa::entity e, float, float, float) { ++hits[e.index()]; }).has_value());
                for (unsigned i = 0; i < hits.size(); ++i) {
                    const double dx = double(xs[i]) - xs[q], dy = double(ys[i]) - ys[q];
                    madi::EXPECT!(hits[i] == unsigned(dx*dx + dy*dy <= double(radius)*radius));
                }
            }
        }
    }

    // 3. ibuki::GridPathfinder zero-allocation A* + std::expected errors via C++29 match
    auto pf = std::make_unique<ibuki::GridPathfinder<16, 16>>();
    for (int y = 0; y < 15; ++y) pf->set_blocked(7, y);
    std::array<ibuki::GridCoord, 256> path_buf{};

    std::expected<std::size_t, ibuki::PathError> res;
    const auto pathing = madi::bench::count([&] { res = pf->find_path({0, 0}, {15, 0}, path_buf); });
    madi::REQUIRE!(pathing.has_value());
    madi::EXPECT!(pathing->allocations == 0u);
    madi::EXPECT!(res.has_value());
    madi::EXPECT!(path_buf[*res - 1u] == ibuki::GridCoord{15, 0});

    ibuki::GridPathfinder<16, 16>::stamps scratch{};
    std::array<ibuki::GridCoord, 256> stamped{};
    scratch.generation = ~0u - 1;
    for (int i = 0; i < 3; ++i) {
        const auto length = pf->find_stamped({0, 0}, {15, 0}, stamped, scratch);
        madi::REQUIRE!(length == res);
        madi::EXPECT!(std::equal(stamped.begin(), stamped.begin() + *length, path_buf.begin()));
    }
    unsigned seed = 1974;
    ibuki::GridPathfinder<16, 16> random;
    for (unsigned trial = 0; trial < 256; ++trial) {
        for (unsigned i = 1; i < 255; ++i) {
            seed = seed * 1664525u + 1013904223u;
            random.set_blocked(i % 16, i / 16, (seed >> 24) < (trial % 128));
        }
        std::array<unsigned, 256> distance{}, queue{};
        distance[0] = 1;
        unsigned end = 1;
        for (unsigned at = 0; at < end; ++at) {
            const auto cell = queue[at];
            const int x = cell % 16, y = cell / 16;
            for (auto [dx, dy] : {ibuki::GridCoord{0, 1}, ibuki::GridCoord{1, 0}, ibuki::GridCoord{0, -1}, ibuki::GridCoord{-1, 0}}) {
                const auto col = x + dx, row = y + dy;
                if (col < 0 || row < 0 || col >= 16 || row >= 16 || random.is_blocked(col, row)) continue;
                const auto next = row * 16 + col;
                if (distance[next]) continue;
                queue[end++] = next;
                distance[next] = distance[cell] + 1;
            }
        }
        const auto ordinary = random.find_path({0, 0}, {15, 15}, path_buf);
        const auto lazy = random.find_stamped({0, 0}, {15, 15}, stamped, scratch);
        madi::REQUIRE!(ordinary == lazy && ordinary.value_or(0) == distance[255]);
        if (ordinary) madi::EXPECT!(std::equal(stamped.begin(), stamped.begin() + *ordinary, path_buf.begin()));
    }
    pf->set_blocked(7, 15);
    const auto blocked_res = pf->find_path({0, 0}, {15, 0}, path_buf);
    madi::EXPECT!(pf->find_stamped({0, 0}, {15, 0}, stamped, scratch) == blocked_res);
    const bool matched_unreachable = match (blocked_res) -> bool {
        case {.value: _} => false;
        case {.error: ibuki::PathError::unreachable} => true;
        case {.error: _} => false;
    };
    madi::EXPECT!(matched_unreachable);
    madi::EXPECT!(ibuki::error_label(ibuki::PathError::goal_blocked) == "goal_blocked");
}

}
