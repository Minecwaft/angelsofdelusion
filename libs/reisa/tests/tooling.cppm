export module reisa_tests.tooling;
import std;
import madi;
import reisa;

namespace reisa_tests::tooling_detail {
struct Position {
    float x, y, z;
};
struct [[=reisa::sparse_set{}, =reisa::track_removals{16}]] Inventory {
    std::int64_t gold;
    reisa::entity owner;
    std::uint32_t slots;
    std::array<std::uint8_t, 4> flags;
};
struct Health {
    std::int32_t hp;
};
struct [[=reisa::event{4}]] Ping {
    std::uint32_t n;
};
using World = reisa::world<reisa::schema<Position, Inventory, Health, Ping>>;
using Commands = reisa::command_set<World>;

struct capture_sink {
    std::array<reisa::trace_event, 64> events{};
    std::uint32_t count = 0;
    inline void on_trace(const reisa::trace_event &e) noexcept {
        if (count < events.size())
            events[count++] = e;
    }
    inline std::uint32_t seen(reisa::trace_kind k) const noexcept {
        std::uint32_t n = 0;
        for (std::uint32_t i = 0; i < count; ++i)
            n += events[i].kind == k;
        return n;
    }
};
}

export namespace reisa_tests::tooling {
using namespace reisa_tests::tooling_detail;

[[=madi::Suite{"tooling", "describe: fields and kinds"}]] void describe_fields() {
    constexpr reisa::component_description d = reisa::describe<Inventory>();
    static_assert(std::string_view{d.name} == "Inventory");
    static_assert(d.fields.size() == 4);
    static_assert(std::string_view{d.fields[0].name} == "gold" && d.fields[0].kind == reisa::field_kind::i64);
    static_assert(d.fields[2].kind == reisa::field_kind::u32 && d.fields[1].kind == reisa::field_kind::entity);
    static_assert(d.fields[3].kind == reisa::field_kind::bytes && d.fields[3].size == 4);
    static_assert(d.fields[2].offset == 16 && d.size == sizeof(Inventory));
    static_assert(d.storage == reisa::backend_kind::sparse_set && !d.track_changes && d.removal_capacity == 16);
    static_assert(d.annotations.size() == 2);
    madi::EXPECT!(d.explain.starts_with("Inventory: sparse_set"));
    constexpr auto p = reisa::describe<Position>();
    madi::EXPECT!(p.storage == reisa::backend_kind::table && p.fields.size() == 3u && p.annotations.empty());
    madi::EXPECT!(std::string_view{p.fields[2].type} == "float" && p.fields[2].offset == 8u);
}

[[=madi::Suite{"tooling", "world_stats + for_each_field"}]] void stats_fields() {
    auto w = std::move(*World::open({.capacity = 1024, .max_tables = 16, .max_queries = 8, .max_dynamic = 4}));
    for (int i = 0; i < 100; ++i)
        (void)w.spawn(Position{}, Health{i});
    for (int i = 0; i < 50; ++i)
        (void)w.spawn(Position{});
    (void)w.query<reisa::read<Position>>().count();
    (void)w.dynamic().define({.name = "rt", .size = 4, .align = 4});
    const reisa::world_stats s = w.stats();
    madi::EXPECT!(s.entities == 150u && s.entity_capacity == 1024u && s.table_rows == 150u);
    madi::EXPECT!(s.tables == 3u && s.table_limit == 16u && s.chunks >= 2u && s.table_bytes > 0u);
    madi::EXPECT!(s.queries == 1u && s.query_limit == 8u && s.runtime_components == 1u && s.runtime_limit == 4u);
    std::uint32_t fields = 0;
    std::uint64_t total = 0;
    reisa::for_each_field(s, [&](std::string_view name, const auto &v) {
        ++fields;
        if (name == "entities" || name == "table_rows")
            total += v;
    });
    madi::EXPECT!(fields == 13u && total == 300u); // 13: large_page_bytes
}

[[=madi::Suite{"tooling", "capacity traces"}]] void trace_capacity() {
    capture_sink sink;
    auto w = std::move(*World::open({.capacity = 8, .max_tables = 2, .max_queries = 1, .trace = reisa::trace_ref::bind(sink)}));
    madi::EXPECT!(static_cast<bool>(w.trace()));
    for (int i = 0; i < 7; ++i)
        (void)w.spawn(Position{});
    madi::REQUIRE_MATCH!(w.spawn(Position{}, Health{1}), {.error: reisa::error::capacity_exhausted});
    madi::EXPECT!(sink.seen(reisa::trace_kind::table_limit) == 1u);
    madi::EXPECT!(w.size() == 7u); // the table is found before an entity is taken
    madi::REQUIRE!(w.spawn(Position{}).has_value());
    madi::REQUIRE_MATCH!(w.spawn(Position{}), {.error: reisa::error::capacity_exhausted});
    madi::EXPECT!(sink.seen(reisa::trace_kind::entity_limit) == 1u);
    (void)w.query<reisa::read<Position>>().count();
    (void)w.query<reisa::read<Health>>().count(); // the one-slot cache is full: scans, reports
    madi::EXPECT!(sink.seen(reisa::trace_kind::query_cache_full) == 1u);
    const auto &q = sink.events[sink.count - 1];
    madi::EXPECT!(q.value == 1u && reisa::level_of(q.kind) == reisa::trace_level::warning);
    madi::EXPECT!(reisa::message(q.kind) == "the query cache is full; the query scans every table");
}

[[=madi::Suite{"tooling", "failure traces"}]] void trace_failures() {
    capture_sink sink;
    auto w = std::move(*World::open({.capacity = 64, .max_tables = 8, .max_dynamic = 1, .trace = reisa::trace_ref::bind(sink)}));
    auto a = *w.spawn(Position{});
    auto cmds = std::move(*Commands::open({.workers = 1, .bytes_per_worker = 4096}));
    auto &b = cmds.buffer(0);
    (void)b.destroy(a);
    (void)b.insert(a, Health{1}); // a is dead by then
    (void)cmds.apply(w);
    madi::EXPECT!(sink.seen(reisa::trace_kind::command_failed) == 1u);
    const auto &c = sink.events[sink.count - 1];
    madi::EXPECT!(c.target == a && c.component == World::id<Health>.value);
    const std::byte junk[20]{};
    madi::REQUIRE_MATCH!(reisa::restore_state(w, junk), {.error: reisa::error::malformed_delta});
    madi::EXPECT!(sink.seen(reisa::trace_kind::restore_failed) == 1u);
    (void)w.dynamic().define({.name = "one", .size = 4, .align = 4});
    madi::REQUIRE_MATCH!(w.dynamic().define({.name = "two", .size = 4, .align = 4}), {.error: reisa::error::capacity_exhausted});
    madi::EXPECT!(sink.seen(reisa::trace_kind::dynamic_rejected) == 1u);
    madi::EXPECT!(sink.events[sink.count - 1].value == static_cast<std::uint64_t>(reisa::error::capacity_exhausted));
    // A world without a sink reports nowhere and behaves the same.
    auto quiet = std::move(*World::open({.capacity = 64, .max_tables = 8}));
    madi::EXPECT!(!quiet.trace());
    madi::REQUIRE_MATCH!(reisa::restore_state(quiet, junk), {.error: reisa::error::malformed_delta});
}

[[=madi::Suite{"tooling", "page_size::large tables report large bytes or trace why not"}]] void large_page_world() {
    capture_sink sink;
    auto w = std::move(*World::open({.capacity = 1u << 16, .max_tables = 8, .trace = reisa::trace_ref::bind(sink), .pages = reisa::page_size::large}));
    for (std::uint32_t i = 0; i < 50000; ++i)
        madi::REQUIRE!(w.spawn(Position{static_cast<float>(i), 0, 0}).has_value());
    const auto s = w.stats();
    if (sink.seen(reisa::trace_kind::large_pages_unavailable) == 0u)
        madi::EXPECT!(s.large_page_bytes > 0u);
    else
        madi::EXPECT!(s.large_page_bytes == 0u);
    madi::EXPECT!(s.large_page_bytes <= s.table_bytes);
    double sum = 0;
    w.query<reisa::read<Position>>().each([&](const Position &p) { sum += p.x; });
    madi::EXPECT!(sum == 49999.0 * 50000.0 / 2.0);
}

[[=madi::Suite{"tooling", "count_stats: moves and probes, compiled out by default"}]] void counted_stats() {
    using Counting = reisa::world<reisa::schema<Position, Inventory, Health, Ping, reisa::count_stats>>;
    static_assert(Counting::counting_stats && !World::counting_stats);
    static_assert(Counting::component_count == World::component_count); // not a component
    static_assert(sizeof(Counting) > sizeof(World));                    // the counters exist only here
    auto w = std::move(*Counting::open({.capacity = 1024, .max_tables = 8}));
    const auto e = *w.spawn(Position{1, 2, 3});
    madi::REQUIRE!(w.insert(e, Health{5}).has_value());
    madi::REQUIRE!(w.insert(e, Inventory{7}).has_value());
    (void)w.get<Health>(e);
    (void)w.get<Health>(e);
    (void)w.has<Health>(e);
    (void)w.set(e, Health{6});
    madi::REQUIRE!(w.remove<Health>(e).has_value());
    const auto h = w.backend_stats<Health>();
    madi::EXPECT!(h.moves == 2u && h.probes == 4u && h.size == 0u && h.capacity == 1024u);
    const auto inv = w.backend_stats<Inventory>();
    madi::EXPECT!(inv.moves == 1u && inv.size == 1u && inv.committed_bytes > 0u);
    auto plain = std::move(*World::open({.capacity = 1024, .max_tables = 8}));
    const auto p = *plain.spawn(Position{}, Health{1});
    (void)plain.get<Health>(p);
    const auto ph = plain.backend_stats<Health>();
    madi::EXPECT!(ph.moves == 0u && ph.probes == 0u && ph.size == 1u);
}
}
