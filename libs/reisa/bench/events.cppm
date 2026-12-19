export module reisa_bench.events;
import std;
import madi.bench;
import reisa;
import reisa_bench.iteration;

export namespace reisa_bench {
inline constexpr std::uint32_t hit_count = 100'000;
inline constexpr float initial_health = 100.0f;
inline constexpr float damage_amount(std::uint32_t index) noexcept { return 1.0f + static_cast<float>(index & 7u) * 0.125f; }

struct Health {
    float current, max;
};
struct [[=reisa::event{hit_count}]] Damage {
    reisa::entity target;
    float amount;
    std::uint32_t source;
};
using event_world = reisa::world<reisa::schema<Health, Damage>>;

struct event_fixture {
    event_world w = std::move(*event_world::open({.capacity = iter_count, .max_tables = 4}));
    std::vector<reisa::entity> handles;
    std::span<const std::uint32_t> order = shuffled_order(); // built here, outside the timed calls
    event_fixture() {
        handles.reserve(iter_count);
        for (std::uint32_t i = 0; i < iter_count; ++i)
            handles.push_back(*w.spawn(Health{initial_health, initial_health}));
    }
};

[[=madi::bench::Benchmark{"deferred_events", "reisa"}, =madi::bench::throughput{.items = hit_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void deferred_events(event_fixture &f) noexcept {
    auto &stream = f.w.events<Damage>();
    const auto order = f.order;
    for (std::uint32_t k = 0; k < hit_count; ++k) {
        const std::uint32_t index = order[k];
        (void)stream.push({f.handles[index], damage_amount(index), 0});
    }
    for (const Damage &d : stream.current())
        (void)f.w.patch<Health>(d.target, [&](Health &h) { h.current -= d.amount; });
    stream.clear_current();
    madi::bench::do_not_optimize!(f.w.get<Health>(f.handles[order[0]])->current);
}

struct [[=reisa::track_changes{}]] Tracked {
    float x, y, z;
};
using change_world = reisa::world<reisa::schema<Tracked, Velocity>>;
inline constexpr std::uint32_t changed_count = iter_count / 100;

inline Tracked as_tracked(Transform t) noexcept { return {t.x, t.y, t.z}; }

struct change_fixture {
    change_world w = std::move(*change_world::open({.capacity = iter_count, .max_tables = 4}));
    std::vector<reisa::entity> handles;
    std::span<const std::uint32_t> order = shuffled_order();
    std::uint32_t window = 0;
    change_fixture() {
        handles.reserve(iter_count);
        for (std::uint32_t i = 0; i < iter_count; ++i)
            handles.push_back(*w.spawn(as_tracked(init_t(i)), init_v(i)));
        (void)w.query<reisa::read<Tracked>, reisa::changed<Tracked>>().count(); // consume the spawns
    }
};

template <bool Filtered> inline float sum_x(change_world &w) noexcept {
    float sum = 0;
    auto body = [&](auto t, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i)
            sum += t.x[i];
    };
    if constexpr (Filtered)
        w.query<reisa::read<Tracked>, reisa::changed<Tracked>>().each_chunk(body);
    else
        w.query<reisa::read<Tracked>>().each_chunk(body);
    return sum;
}

[[=madi::bench::Benchmark{"changed_1pct", "reisa_clustered"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void changed_clustered(change_fixture &f) noexcept {
    f.window = (f.window + changed_count) % iter_count;
    for (std::uint32_t k = 0; k < changed_count; ++k)
        (void)f.w.set(f.handles[f.window + k], as_tracked(init_t(k)));
    madi::bench::do_not_optimize!(sum_x<true>(f.w));
}
[[=madi::bench::Benchmark{"changed_1pct", "reisa_random"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void changed_random(change_fixture &f) noexcept {
    const auto order = f.order;
    f.window = (f.window + changed_count) % iter_count;
    for (std::uint32_t k = 0; k < changed_count; ++k)
        (void)f.w.set(f.handles[order[f.window + k]], as_tracked(init_t(k)));
    madi::bench::do_not_optimize!(sum_x<true>(f.w));
}
struct [[=reisa::track_rows{}]] TrackedRows {
    float x, y, z;
};
using row_change_world = reisa::world<reisa::schema<TrackedRows, Velocity>>;
struct row_change_fixture {
    row_change_world w = std::move(*row_change_world::open({.capacity = iter_count, .max_tables = 4}));
    std::vector<reisa::entity> handles;
    std::span<const std::uint32_t> order = shuffled_order();
    std::uint32_t window = 0;
    row_change_fixture() {
        handles.reserve(iter_count);
        for (std::uint32_t i = 0; i < iter_count; ++i)
            handles.push_back(*w.spawn(TrackedRows{i * 1.0f, 0, 0}, init_v(i)));
        (void)w.query<reisa::read<TrackedRows>, reisa::changed<TrackedRows>>().count();
    }
};
[[=madi::bench::Benchmark{"changed_1pct", "reisa_random_rows"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void changed_random_rows(row_change_fixture &f) noexcept {
    const auto order = f.order;
    f.window = (f.window + changed_count) % iter_count;
    for (std::uint32_t k = 0; k < changed_count; ++k)
        (void)f.w.set(f.handles[order[f.window + k]], TrackedRows{static_cast<float>(k), 0, 0});
    float sum = 0;
    f.w.query<reisa::read<TrackedRows>, reisa::changed<TrackedRows>>().each_chunk([&](auto t, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i)
            sum += t.x[i];
    });
    madi::bench::do_not_optimize!(sum);
}
[[=madi::bench::Benchmark{"changed_1pct", "full_scan"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void changed_full_scan(change_fixture &f) noexcept {
    f.window = (f.window + changed_count) % iter_count;
    for (std::uint32_t k = 0; k < changed_count; ++k)
        (void)f.w.set(f.handles[f.window + k], as_tracked(init_t(k)));
    madi::bench::do_not_optimize!(sum_x<false>(f.w));
}

[[=madi::bench::Benchmark{"deferred_events", "reisa_sorted"}, =madi::bench::throughput{.items = hit_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void deferred_events_sorted(event_fixture &f) noexcept {
    auto &stream = f.w.events<Damage>();
    const auto order = f.order;
    for (std::uint32_t k = 0; k < hit_count; ++k) {
        const std::uint32_t index = order[k];
        (void)stream.push({f.handles[index], damage_amount(index), 0});
    }
    if (!stream.sort_by_target()) std::terminate();
    for (const Damage &d : stream.current())
        (void)f.w.patch<Health>(d.target, [&](Health &h) { h.current -= d.amount; });
    stream.clear_current();
    madi::bench::do_not_optimize!(f.w.get<Health>(f.handles[order[0]])->current);
}
}
