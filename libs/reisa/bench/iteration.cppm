export module reisa_bench.iteration;
import std;
import madi.bench;
import reisa;

export namespace reisa_bench {
inline constexpr std::uint32_t iter_count = 1'000'000;
inline constexpr std::uint32_t fragment_count = 26;
inline constexpr float dt = 1.0f / 60.0f;

struct Transform {
    float x, y, z;
};
struct Velocity {
    float vx, vy, vz;
};
template <std::size_t K> struct Fragment {
    float v;
};

inline Transform init_t(std::uint32_t i) noexcept {
    const float f = static_cast<float>(i & 1023u) * 0.01f;
    return {f, f * 0.5f, -f};
}
inline Velocity init_v(std::uint32_t i) noexcept {
    const float v = 1.0f + static_cast<float>(i & 63u) * 0.02f;
    return {v, -0.5f * v, 0.25f * v};
}

inline const std::vector<std::uint32_t> &shuffled_order() {
    static const std::vector<std::uint32_t> order = [] {
        std::vector<std::uint32_t> o(iter_count);
        for (std::uint32_t i = 0; i < iter_count; ++i)
            o[i] = i;
        std::uint64_t state = 0xD1B54A32D192ED03ULL;
        for (std::uint32_t i = iter_count - 1; i > 0; --i) {
            state ^= state >> 12;
            state ^= state << 25;
            state ^= state >> 27;
            const std::uint64_t random = state * 0x2545F4914F6CDD1DULL;
            std::swap(o[i], o[static_cast<std::uint32_t>(random % (std::uint64_t{i} + 1))]);
        }
        return o;
    }();
    return order;
}

template <reisa::layout L> using iter_world = reisa::world<reisa::schema<reisa::layout_default<L>, Transform, Velocity>>;

template <reisa::layout L, std::size_t... K>
auto fragment_schema(std::index_sequence<K...>) -> reisa::schema<reisa::layout_default<L>, Transform, Velocity, Fragment<K>...>;
template <reisa::layout L>
using fragment_world = reisa::world<decltype(fragment_schema<L>(std::make_index_sequence<fragment_count>{}))>;

template <reisa::layout L, reisa::page_size P = reisa::page_size::large> struct iter_fixture {
    iter_world<L> w = std::move(*iter_world<L>::open({.capacity = iter_count, .max_tables = 8, .pages = P}));
    std::vector<reisa::entity> random; // handles in shuffled_order()
    iter_fixture() {
        std::vector<reisa::entity> created(iter_count);
        for (std::uint32_t i = 0; i < iter_count; ++i)
            created[i] = *w.spawn(init_t(i), init_v(i));
        random.reserve(iter_count);
        for (std::uint32_t i : shuffled_order())
            random.push_back(created[i]);
    }
};

template <reisa::layout L> struct fragment_fixture {
    fragment_world<L> w = std::move(*fragment_world<L>::open({.capacity = iter_count, .max_tables = 64}));
    fragment_fixture() {
        for (std::uint32_t i = 0; i < iter_count; ++i)
            [&]<std::size_t... K>(std::index_sequence<K...>) {
                ((i % fragment_count == K ? (void)w.spawn(init_t(i), init_v(i), Fragment<K>{1.0f}) : void()), ...);
            }(std::make_index_sequence<fragment_count>{});
    }
};

template <class World> inline float integrate(World &w) noexcept {
    float first = 0;
    bool seen = false;
    w.template each_chunk<reisa::write<Transform>, reisa::read<Velocity>>([&](auto t, auto v, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) {
            t.x[i] += v.vx[i] * dt;
            t.y[i] += v.vy[i] * dt;
            t.z[i] += v.vz[i] * dt;
        }
        if (!seen) {
            first = t.x[0];
            seen = true;
        }
    });
    return first;
}

template <reisa::layout L, reisa::page_size P> inline float random_access(iter_fixture<L, P> &f) noexcept {
    for (reisa::entity e : f.random) {
        const Velocity v = *f.w.template get<Velocity>(e);
        (void)f.w.template patch<Transform>(e, [&](Transform &t) {
            t.x += v.vx * dt;
            t.y += v.vy * dt;
            t.z += v.vz * dt;
        });
    }
    return f.w.template get<Transform>(f.random.front())->x;
}

template <reisa::layout L, reisa::page_size P> inline float random_access_at(iter_fixture<L, P> &f) noexcept {
    auto q = f.w.template query<reisa::write<Transform>, reisa::read<Velocity>>();
    for (reisa::entity e : f.random)
        (void)q.at(e, [](Transform &t, const Velocity &v) {
            t.x += v.vx * dt;
            t.y += v.vy * dt;
            t.z += v.vz * dt;
        });
    return f.w.template get<Transform>(f.random.front())->x;
}
template <reisa::layout L, reisa::page_size P> inline float random_access_each_of(iter_fixture<L, P> &f) noexcept {
    f.w.template query<reisa::write<Transform>, reisa::read<Velocity>>().each_of(f.random, [](Transform &t, const Velocity &v) {
        t.x += v.vx * dt;
        t.y += v.vy * dt;
        t.z += v.vz * dt;
    });
    return f.w.template get<Transform>(f.random.front())->x;
}

[[=madi::bench::Benchmark{"random_access", "reisa_aos_at"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void random_access_aos_at(iter_fixture<reisa::layout::aos> &f) noexcept { madi::bench::do_not_optimize!(random_access_at(f)); }
[[=madi::bench::Benchmark{"random_access", "reisa_aos_each_of"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void random_access_aos_each_of(iter_fixture<reisa::layout::aos> &f) noexcept { madi::bench::do_not_optimize!(random_access_each_of(f)); }
[[=madi::bench::Benchmark{"random_access", "reisa_soa_each_of"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void random_access_soa_each_of(iter_fixture<reisa::layout::soa> &f) noexcept { madi::bench::do_not_optimize!(random_access_each_of(f)); }

[[=madi::bench::Benchmark{"iter", "reisa_soa"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void iter_soa(iter_fixture<reisa::layout::soa> &f) noexcept { madi::bench::do_not_optimize!(integrate(f.w)); }
[[=madi::bench::Benchmark{"random_access", "reisa_soa"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void random_access_soa(iter_fixture<reisa::layout::soa> &f) noexcept { madi::bench::do_not_optimize!(random_access(f)); }

[[=madi::bench::Benchmark{"iter", "reisa_aos"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void iter_aos(iter_fixture<reisa::layout::aos> &f) noexcept { madi::bench::do_not_optimize!(integrate(f.w)); }
[[=madi::bench::Benchmark{"random_access", "reisa_aos"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void random_access_aos(iter_fixture<reisa::layout::aos> &f) noexcept { madi::bench::do_not_optimize!(random_access(f)); }

[[=madi::bench::Benchmark{"iter", "reisa_aosoa"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void iter_aosoa(iter_fixture<reisa::layout::aosoa> &f) noexcept { madi::bench::do_not_optimize!(integrate(f.w)); }
[[=madi::bench::Benchmark{"random_access", "reisa_aosoa"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void random_access_aosoa(iter_fixture<reisa::layout::aosoa> &f) noexcept { madi::bench::do_not_optimize!(random_access(f)); }

[[=madi::bench::Benchmark{"fragmented_iter", "reisa"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void fragmented_iter(fragment_fixture<reisa::layout::aos> &f) noexcept { madi::bench::do_not_optimize!(integrate(f.w)); }
[[=madi::bench::Benchmark{"fragmented_iter", "reisa_soa"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void fragmented_soa(fragment_fixture<reisa::layout::soa> &f) noexcept { madi::bench::do_not_optimize!(integrate(f.w)); }

template <std::size_t K> struct Lane {
    float v;
};
template <std::size_t... K> auto lane_schema(std::index_sequence<K...>) -> reisa::schema<Lane<K>...>;
using lane_world = reisa::world<decltype(lane_schema(std::make_index_sequence<8>{}))>;

template <reisa::page_size P = reisa::page_size::large> struct basic_lane_fixture {
    lane_world w = std::move(*lane_world::open({.capacity = iter_count, .max_tables = 8, .pages = P}));
    basic_lane_fixture() {
        for (std::uint32_t i = 0; i < iter_count; ++i) {
            const float f = static_cast<float>(i & 255u) * 0.001f;
            (void)w.spawn(Lane<0>{0}, Lane<1>{f}, Lane<2>{f}, Lane<3>{f}, Lane<4>{f}, Lane<5>{f}, Lane<6>{f}, Lane<7>{f});
        }
    }
};

using lane_fixture = basic_lane_fixture<>;
template <reisa::page_size P> inline void iter8_step(basic_lane_fixture<P> &f) noexcept {
    float first = 0;
    f.w.template query<reisa::write<Lane<0>>, reisa::read<Lane<1>>, reisa::read<Lane<2>>, reisa::read<Lane<3>>, reisa::read<Lane<4>>,
              reisa::read<Lane<5>>, reisa::read<Lane<6>>, reisa::read<Lane<7>>>()
        .each_chunk([&](auto a, auto b, auto c, auto d, auto e, auto g, auto h,
                        auto k, std::size_t n) {
            for (std::size_t i = 0; i < n; ++i)
                a.v[i] += b.v[i] + c.v[i] + d.v[i] + e.v[i] + g.v[i] + h.v[i] + k.v[i];
            first = a.v[0];
        });
    madi::bench::do_not_optimize!(first);
}
[[=madi::bench::Benchmark{"iter8", "reisa"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void iter8(lane_fixture &f) noexcept { iter8_step(f); }

struct Sleeping {};
struct [[=reisa::fragmenting{}]] FragSleeping {};
inline bool sleeps(std::uint32_t i) noexcept {
    std::uint64_t z = i + 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return ((z ^ (z >> 31)) & 1u) != 0;
}
using filter_world = reisa::world<reisa::schema<Transform, Velocity, Sleeping, FragSleeping>>;
template <bool Fragmenting> struct filter_fixture {
    std::unique_ptr<reisa::mask_scratch> scratch;
    filter_world w = std::move(*filter_world::open({.capacity = iter_count, .max_tables = 8}));
    filter_fixture() {
        auto workspace=reisa::mask_scratch::open();
        if (!workspace) std::terminate();
        scratch=std::move(*workspace);
        for (std::uint32_t i = 0; i < iter_count; ++i) {
            if (!sleeps(i))
                (void)w.spawn(init_t(i), init_v(i));
            else if constexpr (Fragmenting)
                (void)w.spawn(init_t(i), init_v(i), FragSleeping{});
            else
                (void)w.spawn(init_t(i), init_v(i), Sleeping{});
        }
    }
};
template <class Tag> inline float integrate_awake(filter_world &w) noexcept {
    float first = 0;
    w.query<reisa::write<Transform>, reisa::read<Velocity>, reisa::without<Tag>>().each_chunk(
        [&](auto t, auto v, std::size_t n) {
            for (std::size_t i = 0; i < n; ++i) {
                t.x[i] += v.vx[i] * dt;
                t.y[i] += v.vy[i] * dt;
                t.z[i] += v.vz[i] * dt;
            }
            first = t.x[0];
        });
    return first;
}
[[=madi::bench::Benchmark{"filtered_iter", "reisa_tag"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void filtered_tag(filter_fixture<false> &f) noexcept { madi::bench::do_not_optimize!(integrate_awake<Sleeping>(f.w)); }
// The bitset tag through each_chunk_masked: one body call per chunk, the pass bits
// turned into masked stores, instead of one call per run of about two rows.
inline float integrate_awake_masked(filter_world &w, reisa::mask_scratch& scratch) noexcept {
    float first = 0;
    w.query<reisa::write<Transform>, reisa::read<Velocity>, reisa::without<Sleeping>>().each_chunk_masked(scratch,
        [&](auto t, auto v, std::size_t n, std::span<const std::uint8_t> pass) {
            for (std::size_t i = 0; i < n; ++i) {
                // A select, not a branch: rows that do not pass get + 0 and keep their value.
                const float k = pass[i] ? dt : 0.0f;
                t.x[i] += v.vx[i] * k;
                t.y[i] += v.vy[i] * k;
                t.z[i] += v.vz[i] * k;
            }
            first = t.x[0];
        });
    return first;
}
[[=madi::bench::Benchmark{"filtered_iter", "reisa_tag_masked"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void filtered_tag_masked(filter_fixture<false> &f) noexcept { madi::bench::do_not_optimize!(integrate_awake_masked(f.w,*f.scratch)); }
// The default storage rule with the schema's systems listed: Dormant carries no annotation;
// the listed system filters on it, so inference makes it a fragmenting tag.
struct Dormant {};
template <class W>
inline float integrate_dormant(reisa::query<W, reisa::write<Transform>, reisa::read<Velocity>, reisa::without<Dormant>> q) noexcept {
    float first = 0;
    q.each_chunk([&](auto t, auto v, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) {
            t.x[i] += v.vx[i] * dt;
            t.y[i] += v.vy[i] * dt;
            t.z[i] += v.vz[i] * dt;
        }
        first = t.x[0];
    });
    return first;
}
using listed_filter_world = reisa::world<reisa::schema<Transform, Velocity, Dormant, reisa::systems<^^integrate_dormant>>>;
static_assert(listed_filter_world::info_of<Dormant>.rule == reisa::inference_rule::system_filtered);
struct listed_filter_fixture {
    listed_filter_world w = std::move(*listed_filter_world::open({.capacity = iter_count, .max_tables = 8}));
    listed_filter_fixture() {
        for (std::uint32_t i = 0; i < iter_count; ++i) {
            if (!sleeps(i))
                (void)w.spawn(init_t(i), init_v(i));
            else
                (void)w.spawn(init_t(i), init_v(i), Dormant{});
        }
    }
};
[[=madi::bench::Benchmark{"filtered_iter", "reisa_default_systems"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void filtered_default_systems(listed_filter_fixture &f) noexcept {
    madi::bench::do_not_optimize!(integrate_dormant(
        f.w.query<reisa::write<Transform>, reisa::read<Velocity>, reisa::without<Dormant>>()));
}
[[=madi::bench::Benchmark{"filtered_iter", "reisa_fragmenting"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void filtered_fragmenting(filter_fixture<true> &f) noexcept { madi::bench::do_not_optimize!(integrate_awake<FragSleeping>(f.w)); }

struct [[=reisa::sparse_set{}]] GTransform {
    float x, y, z;
};
struct [[=reisa::sparse_set{}]] GVelocity {
    float vx, vy, vz;
};
using group_world = reisa::world<reisa::schema<GTransform, GVelocity, reisa::group<GTransform, GVelocity>>>;
struct group_fixture {
    group_world w = std::move(*group_world::open({.capacity = iter_count, .max_tables = 4}));
    group_fixture() {
        for (std::uint32_t i = 0; i < iter_count; ++i) {
            const Transform t = init_t(i);
            const Velocity v = init_v(i);
            (void)w.spawn(GTransform{t.x, t.y, t.z}, GVelocity{v.vx, v.vy, v.vz});
        }
    }
};
inline void integrate_group(std::uint32_t n, GTransform *__restrict t, const GVelocity *__restrict v) noexcept {
    for (std::uint32_t i = 0; i < n; ++i) {
        t[i].x += v[i].vx * dt;
        t[i].y += v[i].vy * dt;
        t[i].z += v[i].vz * dt;
    }
}
[[=madi::bench::Benchmark{"iter", "reisa_group"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void iter_group(group_fixture &f) noexcept {
    float first = 0;
    f.w.each_group_chunk<GTransform, GVelocity>([&](std::uint32_t n, GTransform *t, GVelocity *v) {
        integrate_group(n, t, v);
        first = t[0].x;
    });
    madi::bench::do_not_optimize!(first);
}

template <bool Cold> struct Body;
template <> struct Body<false> {
    float x, y, z, vx, vy, vz;
    std::array<float, 10> payload;
};
template <> struct Body<true> {
    float x, y, z, vx, vy, vz;
    [[=reisa::cold{}]] std::array<float, 10> payload;
};
template <bool Cold> using body_world = reisa::world<reisa::schema<Body<Cold>>>;
template <bool Cold> struct body_fixture {
    body_world<Cold> w = std::move(*body_world<Cold>::open({.capacity = iter_count, .max_tables = 4}));
    body_fixture() {
        for (std::uint32_t i = 0; i < iter_count; ++i) {
            const Transform t = init_t(i);
            const Velocity v = init_v(i);
            Body<Cold> b{t.x, t.y, t.z, v.vx, v.vy, v.vz, {}};
            (void)w.spawn(b);
        }
    }
};
template <bool Cold> inline float integrate_bodies(body_world<Cold> &w) noexcept {
    float first = 0;
    w.template each_chunk<reisa::write<Body<Cold>>>([&](auto b, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) {
            b.x[i] += b.vx[i] * dt;
            b.y[i] += b.vy[i] * dt;
            b.z[i] += b.vz[i] * dt;
        }
        first = b.x[0];
    });
    return first;
}
[[=madi::bench::Benchmark{"cold_iter", "reisa_aos"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void cold_iter_aos(body_fixture<false> &f) noexcept { madi::bench::do_not_optimize!(integrate_bodies(f.w)); }
[[=madi::bench::Benchmark{"cold_iter", "reisa_cold"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void cold_iter_cold(body_fixture<true> &f) noexcept { madi::bench::do_not_optimize!(integrate_bodies(f.w)); }

[[=madi::bench::Benchmark{"iter", "reisa_aos_small_pages"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void iter_aos_small(iter_fixture<reisa::layout::aos, reisa::page_size::standard> &f) noexcept { madi::bench::do_not_optimize!(integrate(f.w)); }
[[=madi::bench::Benchmark{"random_access", "reisa_aos_small_pages"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void random_access_aos_small(iter_fixture<reisa::layout::aos, reisa::page_size::standard> &f) noexcept {
    madi::bench::do_not_optimize!(random_access(f));
}
[[=madi::bench::Benchmark{"random_access", "reisa_aos_each_of_small_pages"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void random_access_aos_each_of_small(iter_fixture<reisa::layout::aos, reisa::page_size::standard> &f) noexcept {
    madi::bench::do_not_optimize!(random_access_each_of(f));
}
[[=madi::bench::Benchmark{"iter8", "reisa_small_pages"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void iter8_small(basic_lane_fixture<reisa::page_size::standard> &f) noexcept { iter8_step(f); }
}
