export module reisa_tests.change;
import std;
import madi;
import madi.bench;
import reisa;
import hoshino;

namespace reisa_tests::change_detail {
struct [[=reisa::track_removals{4}, =reisa::track_changes{}]] Position {
    float x, y, z;
};
struct [[=reisa::track_changes{}]] Velocity {
    float x, y, z;
};
struct [[=reisa::sparse_set{}, =reisa::track_removals{16}]] Burning {
    float seconds;
};
struct [[=reisa::event{64}]] Damage {
    reisa::entity target;
    float amount;
    std::uint32_t flags; // explicit: components (events included) may not have padding
};

using World = reisa::world<reisa::schema<Position, Velocity, Burning, Damage>>;

template <reisa::layout L> struct [[=reisa::track_rows{}]] Heat {
    float value;
    float rate;
};
struct Marker {};
template <reisa::layout L> using RowWorld = reisa::world<reisa::schema<reisa::layout_default<L>, Heat<L>, Velocity, Marker>>;

inline World open_world() { return std::move(*World::open({.capacity = 1u << 16, .max_tables = 16})); }

inline std::uint32_t changed_rows(World &w) { return w.query<reisa::read<Position>, reisa::changed<Position>>().count(); }
}

export namespace reisa_tests::change {
using namespace reisa_tests::change_detail;

[[=madi::Suite{"change", "changed<T> sees writes since its last run, per chunk"}]] void changed_ticks() {
    auto w = open_world();
    std::vector<reisa::entity> es;
    for (std::uint32_t i = 0; i < 4000; ++i)
        es.push_back(*w.spawn(Position{}, Velocity{}));
    const std::uint32_t chunk_rows = 1u << w.tables().header(1).shift;
    madi::EXPECT!(changed_rows(w) == 4000u); // the first run sees everything
    madi::EXPECT!(changed_rows(w) == 0u);    // nothing changed since
    madi::REQUIRE_MATCH!(w.set(es[0], Position{1, 0, 0}), {.value});
    madi::EXPECT!(changed_rows(w) == chunk_rows); // the chunk of es[0], whole
    // A write between two runs in the same frame is seen by the next run, and only once.
    madi::REQUIRE_MATCH!(w.patch<Position>(es[3999], [](Position &p) { p.x = 2; }), {.value});
    const std::uint32_t last_chunk_rows = 4000u % chunk_rows == 0 ? chunk_rows : 4000u % chunk_rows;
    madi::EXPECT!(changed_rows(w) == last_chunk_rows);
    madi::EXPECT!(changed_rows(w) == 0u);
}

[[=madi::Suite{"change", "the last change tick rebases without losing the next write"}]]
void rebase_tick() {
    using W = reisa::world<reisa::schema<Velocity>>;
    auto w = std::move(*W::open({.capacity = 16}));
    std::vector<std::byte> image(reisa::state_size(w));
    madi::REQUIRE!(reisa::save_state(w, image).has_value());
    // This table-only v2 image ends with the world tick and zero cursor count.
    const auto last = std::numeric_limits<reisa::change_tick>::max();
    std::memcpy(image.data() + image.size() - sizeof(last) - sizeof(std::uint32_t), &last, sizeof(last));
    madi::REQUIRE!(reisa::restore_state(w, image).has_value());
    madi::REQUIRE!(w.tick() == last);
    auto e = w.spawn(Velocity{});
    madi::REQUIRE!(e.has_value());
    auto q = w.query<reisa::changed<Velocity>>();
    madi::EXPECT!(q.count() == 1u && q.count() == 0u);
    madi::EXPECT!(w.tick() < last);
    madi::REQUIRE!(w.set(*e, Velocity{1, 2, 3}).has_value());
    madi::EXPECT!(q.count() == 1u && q.count() == 0u);
}

[[=madi::Suite{"change", "dynamic row filters and cursors survive reordered cache registration"}]]
void dynamic_rows() {
    using H = Heat<reisa::layout::soa>;
    using W = RowWorld<reisa::layout::soa>;
    auto a = std::move(*W::open({.capacity = 64}));
    for (unsigned i = 0; i < 32; ++i) (void)a.spawn(H{}, Velocity{});
    auto run = [](W &w) {
        auto q = w.dynamic().query({.write = {W::id<H>}, .changed = {W::id<H>}});
        unsigned rows = 0;
        q->each_chunk([&](const auto &chunk) { rows += chunk.size(); });
        return rows;
    };
    madi::EXPECT!(run(a) == 32u && run(a) == 0u);
    madi::REQUIRE!(a.set(a.at(5), H{1, 0}).has_value());
    std::vector<std::byte> image(reisa::state_size(a));
    madi::REQUIRE!(reisa::save_state(a, image).has_value());
    auto b = std::move(*W::open({.capacity = 64}));
    (void)b.query<reisa::added<Velocity>>().count();
    madi::REQUIRE!(reisa::restore_state(b, image).has_value());
    madi::EXPECT!(run(b) == 1u && run(b) == 0u);
    madi::EXPECT!(b.query<reisa::added<Velocity>>().count() == 32u);
}

[[=madi::Suite{"change", "structural calls during iteration report typed errors"}]]
void structural_errors() {
    auto w = open_world();
    auto e = *w.spawn(Position{});
    unsigned failures = 0;
    w.query<reisa::read<Position>>().each([&](const Position &) {
        for (auto r : {w.destroy(e), w.remove<Position>(e), w.insert(e, Velocity{}), w.clear()})
            failures += !r && r.error() == reisa::error::structural_change_during_iteration;
    });
    madi::EXPECT!(failures == 4 && w.alive(e));
}

struct Decision {
    using indexed_targets = void;
    reisa::entity target;
};
[[=madi::Suite{"change", "dense indexed retries keep the last revision at capacity"}]] void dense_retry() {
    auto stream = std::move(*reisa::event_stream<Decision>::open(6, 8));
    for (auto i : {2u, 0u, 2u, 1u}) stream.mark_target(reisa::entity::make(i, 1));
    stream.mark_target(reisa::entity::make(0, 2));
    stream.mark_target(reisa::entity::make(2, 3));
    unsigned order = 0;
    unsigned fail_at = 0;
    auto commit = [&](reisa::entity e) noexcept -> reisa::result<void> {
        if (e.index() == fail_at && fail_at < 2) {
            ++fail_at;
            return std::unexpected(reisa::error::queue_full);
        }
        order = order * 100 + 10 * e.index() + e.generation();
        return {};
    };
    madi::EXPECT!(!stream.drain_targets(commit).has_value() && order == 0u);
    madi::EXPECT!(!stream.drain_targets(commit).has_value() && order == 2u);
    madi::REQUIRE!(stream.drain_targets(commit).has_value());
    madi::EXPECT!(order == 21123u && stream.current().empty());
}

[[=madi::Suite{"change", "indexed overflow retries only unfinished targets"}]] void retry_targets() {
    auto stream = std::move(*reisa::event_stream<Decision>::open(3, 8));
    for (auto i : {2u, 1u, 1u, 2u, 3u}) stream.mark_target(reisa::entity::make(i, 1));
    stream.mark_target(reisa::entity::make(2, 2));
    unsigned order = 0;
    bool fail = true;
    auto commit = [&](reisa::entity e) noexcept -> reisa::result<void> {
        if (e.index() == 2 && std::exchange(fail, false)) return std::unexpected(reisa::error::queue_full);
        order = order * 100 + 10 * e.index() + e.generation();
        return {};
    };
    madi::EXPECT!(!stream.drain_targets(commit).has_value());
    madi::REQUIRE!(stream.drain_targets(commit).has_value());
    madi::EXPECT!(order == 112231u);
}

[[=madi::Suite{"change", "a changed writer does not trigger itself"}]] void self_write() {
    auto w = open_world();
    auto e = *w.spawn(Position{});
    auto q = w.query<reisa::write<Position>, reisa::changed<Position>>();
    unsigned visits = 0;
    auto run = [&] { q.each_chunk([&](auto p, std::size_t n) { p.x[0] += 1; visits += n; }); };
    run();
    run();
    madi::EXPECT!(visits == 1u);
    madi::REQUIRE!(w.set(e, Position{}).has_value());
    run();
    madi::EXPECT!(visits == 2u);
}

[[=madi::Suite{"change", "write terms stamp the chunks they visit"}]] void write_terms_stamp() {
    auto w = open_world();
    for (std::uint32_t i = 0; i < 1000; ++i)
        (void)w.spawn(Position{}, Velocity{});
    (void)changed_rows(w);
    madi::EXPECT!(changed_rows(w) == 0u);
    w.query<reisa::read<Velocity>>().each_chunk([](auto, std::size_t) {});
    madi::EXPECT!(changed_rows(w) == 0u); // a read term stamps nothing
    w.query<reisa::write<Position>>().each_chunk([](auto p, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i)
            p.x[i] += 1;
    });
    madi::EXPECT!(changed_rows(w) == 1000u);
}

[[=madi::Suite{"change", "added<T> sees spawns and inserts"}]] void added_ticks() {
    auto w = open_world();
    auto added_rows = [&] { return w.query<reisa::read<Velocity>, reisa::added<Velocity>>().count(); };
    auto a = *w.spawn(Position{}, Velocity{});
    madi::EXPECT!(added_rows() == 1u);
    madi::EXPECT!(added_rows() == 0u);
    auto b = *w.spawn(Position{});
    madi::REQUIRE_MATCH!(w.insert(b, Velocity{}), {.value});
    madi::EXPECT!(added_rows() == 2u); // b's insert; a shares its chunk
    madi::REQUIRE_MATCH!(w.set(a, Velocity{1, 1, 1}), {.value});
    madi::EXPECT!(added_rows() == 0u); // a change is not an add
}

[[=madi::Suite{"change", "a row moved by swap-remove keeps its change visible"}]] void moves_keep_changes() {
    auto w = open_world();
    std::vector<reisa::entity> es;
    for (std::uint32_t i = 0; i < 4000; ++i)
        es.push_back(*w.spawn(Position{}, Velocity{}));
    const std::uint32_t chunk_rows = 1u << w.tables().header(1).shift;
    (void)changed_rows(w);
    madi::REQUIRE_MATCH!(w.set(es.back(), Position{9, 9, 9}), {.value});
    madi::REQUIRE_MATCH!(w.destroy(es[0]), {.value});
    std::uint32_t seen_moved = 0;
    w.query<reisa::read<Position>, reisa::changed<Position>>().each([&](reisa::entity e, const Position &p) {
        seen_moved += (e == es.back() && p.x == 9.0f);
    });
    madi::EXPECT!(seen_moved == 1u);
    madi::EXPECT!(chunk_rows >= 16u);
}

[[=madi::Suite{"change", "removal logs record removes and destroys until advance"}]] void removal_logs() {
    auto w = open_world();
    auto a = *w.spawn(Position{}, Burning{1});
    auto b = *w.spawn(Position{}, Velocity{});
    madi::REQUIRE_MATCH!(w.remove<Burning>(a), {.value});
    madi::REQUIRE_MATCH!(w.destroy(b), {.value});
    madi::EXPECT!(w.removed<Burning>().size() == 1u && w.removed<Burning>()[0] == a);
    madi::EXPECT!(w.removed<Position>().size() == 1u && w.removed<Position>()[0] == b);
    w.advance();
    madi::EXPECT!(w.removed<Burning>().empty() && w.removed<Position>().empty());
    // Capacity 4: the fifth removal in a frame overflows instead of growing.
    std::vector<reisa::entity> es;
    for (int i = 0; i < 5; ++i)
        es.push_back(*w.spawn(Position{}));
    for (auto e : es)
        (void)w.destroy(e);
    madi::EXPECT!(w.removed<Position>().size() == 4u);
    madi::EXPECT!(w.removed_overflow<Position>() == 1u);
}

[[=madi::Suite{"change", "event streams are double-buffered and bounded"}]] void event_streams() {
    auto w = open_world();
    auto e = *w.spawn(Position{});
    auto &damage = w.events<Damage>();
    for (int i = 0; i < 3; ++i)
        madi::REQUIRE_MATCH!(damage.push({e, 1.0f + i}), {.value});
    madi::EXPECT!(damage.current().size() == 3u && damage.previous().empty());
    w.advance(); // frame N + 1: last frame's events are still readable
    madi::EXPECT!(damage.current().empty() && damage.previous().size() == 3u);
    madi::EXPECT!(damage.previous()[2].amount == 3.0f);
    madi::REQUIRE_MATCH!(damage.push({e, 7}), {.value});
    w.advance(); // frame N + 2: the first frame's events are gone
    madi::EXPECT!(damage.previous().size() == 1u && damage.previous()[0].amount == 7.0f);
    for (int i = 0; i < 64; ++i)
        madi::REQUIRE_MATCH!(damage.push({e, 0}), {.value});
    madi::REQUIRE_MATCH!(damage.push({e, 0}), {.error: reisa::error::queue_full});
    madi::EXPECT!(damage.current().size() == 64u && damage.dropped() == 1u);
}

[[=madi::Suite{"change", "concurrent pushes lose nothing"}]] void concurrent_pushes() {
    auto s = std::move(*reisa::event_stream<Damage>::open(40'000));
    {
        std::array<std::jthread, 4> workers;
        for (std::uint32_t t = 0; t < workers.size(); ++t)
            workers[t] = std::jthread([&s, t] {
                for (std::uint32_t i = 0; i < 10'000; ++i)
                    (void)s.push({reisa::entity::make(t * 10'000 + i, 1), 1.0f});
            });
    }
    madi::REQUIRE!(s.current().size() == 40'000u);
    std::vector<bool> seen(40'000);
    for (const Damage &d : s.current())
        seen[d.target.index()] = true;
    madi::EXPECT!(std::ranges::all_of(seen, [](bool b) { return b; }));
}

[[=madi::Suite{"change", "events and change queries do not allocate"}]] void no_allocation() {
    auto w = open_world();
    std::vector<reisa::entity> es;
    for (std::uint32_t i = 0; i < 2000; ++i)
        es.push_back(*w.spawn(Position{}, Velocity{}));
    (void)changed_rows(w);
    auto measured = madi::bench::count([&] {
        for (int frame = 0; frame < 8; ++frame) {
            for (std::uint32_t i = 0; i < 32; ++i)
                (void)w.events<Damage>().push({es[i], 1});
            (void)w.set(es[frame * 100], Position{1, 1, 1});
            (void)changed_rows(w);
            w.advance();
        }
    });
    madi::REQUIRE!(measured.has_value());
    madi::EXPECT!(measured->allocations_tracked);
    madi::EXPECT!(measured->allocations == 0u);
}
template <reisa::layout L> void row_ticks() {
    using H = Heat<L>;
    auto w = std::move(*RowWorld<L>::open({.capacity = 1u << 16, .max_tables = 16}));
    std::vector<reisa::entity> es;
    for (std::uint32_t i = 0; i < 3000; ++i)
        es.push_back(*w.spawn(H{static_cast<float>(i), 0}, Velocity{}));
    auto changed = [&] {
        std::vector<float> seen(es.size());
        std::size_t count{};
        w.template query<reisa::read<H>, reisa::changed<H>>().each_chunk([&](auto h, std::size_t n) {
            for (std::size_t i = 0; i < n; ++i)
                if (count < seen.size()) seen[count++] = h.value[i];
                else ++count;
        });
        madi::EXPECT!(count <= seen.size());
        seen.resize(count);
        std::ranges::sort(seen);
        return seen;
    };
    madi::EXPECT!(changed().size() == 3000u); // spawns
    madi::EXPECT!(changed().empty());
    madi::REQUIRE!(w.set(es[5], H{5, 1}).has_value());
    madi::REQUIRE!(w.template patch<H>(es[2900], [](H &h) { h.rate = 2; }).has_value());
    madi::EXPECT!((changed() == std::vector<float>{5, 2900}));
    madi::REQUIRE!(w.set(es[7], H{7, 0}).has_value());
    madi::REQUIRE!(w.insert(es[7], Marker{}).has_value());
    madi::REQUIRE!(w.insert(es[8], Marker{}).has_value()); // unchanged row, moved
    madi::EXPECT!((changed() == std::vector<float>{7}));
    madi::REQUIRE!(w.destroy(es[0]).has_value()); // swap-remove moves the last row (2999) into row 0
    madi::EXPECT!(changed().empty());
    // Query writes stamp the rows they visit, and only those.
    w.template query<reisa::write<H>, reisa::with<Marker>>().each_chunk([](auto h, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i)
            h.rate[i] += 1;
    });
    madi::EXPECT!((changed() == std::vector<float>{7, 8}));
    std::uint32_t visits = 0;
    w.template query<reisa::write<H>, reisa::read<Velocity>>().each([&](H &, const Velocity &) { ++visits; });
    madi::EXPECT!(visits == 2999u);
    madi::EXPECT!(changed().size() == 2999u);
    madi::REQUIRE!(w.set(es[100], H{100, 0}).has_value());
    madi::EXPECT!((w.template query<reisa::read<H>, reisa::changed<H>>().count() == 1u));
    // The ticks are snapshot state: a restored world sees the same changes.
    madi::REQUIRE!(w.set(es[200], H{200, 0}).has_value());
    auto ring = std::move(*reisa::rollback_ring::open({.slots = 2, .bytes_per_slot = 1u << 20}));
    madi::REQUIRE!(ring.save(w, 0).has_value());
    madi::REQUIRE!(w.set(es[300], H{300, 0}).has_value());
    madi::REQUIRE!(ring.restore(w, 0).has_value());
    madi::EXPECT!((changed() == std::vector<float>{200}));
}
[[=madi::Suite{"change", "soa: track_rows changes are per row"}]] void rows_soa() { row_ticks<reisa::layout::soa>(); }
[[=madi::Suite{"change", "aos: track_rows changes are per row"}]] void rows_aos() { row_ticks<reisa::layout::aos>(); }
[[=madi::Suite{"change", "aosoa: track_rows changes are per row"}]] void rows_aosoa() { row_ticks<reisa::layout::aosoa>(); }
namespace radix_detail {
struct Item {
    std::uint32_t key;
    std::uint32_t order; // push order, to check stability
};
struct Health {
    float hp;
};
struct [[=reisa::event{512}]] Hit {
    reisa::entity target;
    std::uint32_t order;
    std::uint32_t pad; // components and events are padding-free
};
using HitWorld = reisa::world<reisa::schema<Health, Hit>>;
}

[[=madi::Suite{"change", "radix_sort is a stable sort"}]] void radix_stable() {
    using radix_detail::Item;
    std::uint64_t rng = 0xD1B54A32D192ED03ULL;
    auto next = [&] {
        rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
        return rng;
    };
    for (std::uint32_t size : {0u, 1u, 2u, 17u, 1000u, 70000u}) {
        for (std::uint32_t width : {8u, 20u, 32u}) {
            std::vector<Item> v(size), scratch(size);
            for (std::uint32_t i = 0; i < size; ++i)
                v[i] = {static_cast<std::uint32_t>(next()) & (width == 32 ? ~0u : (1u << width) - 1), i};
            auto want = v;
            std::ranges::stable_sort(want, {}, &Item::key);
            madi::REQUIRE!(hoshino::radix_sort<32>(std::span<Item>(v), std::span<Item>(scratch), [](const Item &x) { return x.key; })
                               .has_value());
            madi::EXPECT!(std::ranges::equal(v, want, [](const Item &a, const Item &b) { return a.key == b.key && a.order == b.order; }));
        }
    }
    std::vector<Item> v(4), small(3);
    madi::EXPECT!(!hoshino::radix_sort<32>(std::span<Item>(v), std::span<Item>(small), [](const Item &x) { return x.key; }).has_value());
    madi::EXPECT!(!hoshino::radix_sort<32>(std::span<Item>(v), std::span<Item>(v), [](const Item &x) { return x.key; }).has_value());
}

[[=madi::Suite{"change", "sort_by_target orders this frame's events"}]] void events_sorted() {
    using namespace radix_detail;
    auto w = std::move(*HitWorld::open({.capacity = 1024, .max_tables = 4}));
    std::vector<reisa::entity> es;
    for (std::uint32_t i = 0; i < 64; ++i)
        es.push_back(*w.spawn(Health{1.0f}));
    auto &hits = w.events<Hit>();
    for (std::uint32_t k = 0; k < 300; ++k)
        madi::REQUIRE!(hits.push({es[(k * 37) % 64], k, 0}).has_value());
    w.advance(); // these become previous(): sorting must not touch them
    for (std::uint32_t k = 0; k < 400; ++k)
        madi::REQUIRE!(hits.push({es[(k * 13 + 5) % 64], 1000 + k, 0}).has_value());
    std::vector<Hit> before(hits.previous().begin(), hits.previous().end());
    auto measured = madi::bench::count([&] { madi::REQUIRE!(hits.sort_by_target().has_value()); });
    madi::REQUIRE!(measured.has_value());
    madi::EXPECT!(measured->allocations_tracked && measured->allocations == 0u);
    const auto now = hits.current();
    madi::EXPECT!(now.size() == 400u);
    bool ordered = true;
    for (std::size_t i = 1; i < now.size(); ++i)
        ordered &= now[i - 1].target.index() < now[i].target.index() ||
                   (now[i - 1].target == now[i].target && now[i - 1].order < now[i].order);
    madi::EXPECT!(ordered);
    madi::EXPECT!(std::ranges::equal(hits.previous(), before, [](const Hit &a, const Hit &b) { return a.order == b.order; }));
}
}
