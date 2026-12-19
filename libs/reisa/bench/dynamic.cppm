export module reisa_bench.dynamic;
import std;
import madi.bench;
import reisa;
import reisa_bench.iteration;

export namespace reisa_bench {
template <reisa::layout L> using runtime_world = reisa::world<reisa::schema<reisa::layout_default<L>>>;

template <reisa::layout L> struct runtime_fixture {
    runtime_world<L> w = std::move(*runtime_world<L>::open({.capacity = iter_count, .max_tables = 8}));
    reisa::component_id t, v;
    reisa::result<reisa::dynamic_query<runtime_world<L>>> q = std::unexpected(reisa::error::invalid_argument);
    runtime_fixture() {
        auto d = w.dynamic();
        static constexpr reisa::field_desc xyz[]{
            {"x", reisa::field_kind::f32, 0}, {"y", reisa::field_kind::f32, 4}, {"z", reisa::field_kind::f32, 8}};
        t = *d.define({.name = "Transform", .size = 12, .align = 4, .fields = xyz, .kind = L});
        v = *d.define({.name = "Velocity", .size = 12, .align = 4, .fields = xyz, .kind = L});
        for (std::uint32_t i = 0; i < iter_count; ++i) {
            const auto e = *w.create();
            const Transform tv = init_t(i);
            const Velocity vv = init_v(i);
            (void)d.insert(e, t, std::as_bytes(std::span{&tv, 1}));
            (void)d.insert(e, v, std::as_bytes(std::span{&vv, 1}));
        }
        q = d.query({.write = {t}, .read = {v}});
    }
};

inline void axpy3(float *__restrict tx, float *__restrict ty, float *__restrict tz, const float *__restrict vx,
                  const float *__restrict vy, const float *__restrict vz, std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
        tx[i] += vx[i] * dt;
        ty[i] += vy[i] * dt;
        tz[i] += vz[i] * dt;
    }
}
inline void integrate_rows(Transform *__restrict t, const Velocity *__restrict v, std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
        t[i].x += v[i].vx * dt;
        t[i].y += v[i].vy * dt;
        t[i].z += v[i].vz * dt;
    }
}

inline float runtime_integrate_soa(runtime_fixture<reisa::layout::soa> &f) noexcept {
    float first = 0;
    bool seen = false;
    f.q->each_chunk([&](const reisa::dynamic_chunk &c) {
        const auto tx = c.column<float>(0, 0);
        axpy3(tx.data(), c.column<float>(0, 1).data(), c.column<float>(0, 2).data(), c.column<const float>(1, 0).data(),
              c.column<const float>(1, 1).data(), c.column<const float>(1, 2).data(), c.size());
        if (!seen)
            first = tx[0], seen = true;
    });
    return first;
}

inline float runtime_integrate_aos(runtime_fixture<reisa::layout::aos> &f) noexcept {
    float first = 0;
    bool seen = false;
    f.q->each_chunk([&](const reisa::dynamic_chunk &c) {
        const auto t = c.rows<Transform>(0);
        integrate_rows(t.data(), c.rows<const Velocity>(1).data(), c.size());
        if (!seen)
            first = t[0].x, seen = true;
    });
    return first;
}

[[=madi::bench::Benchmark{"runtime_vs_static", "static_soa"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void rvs_static_soa(iter_fixture<reisa::layout::soa> &f) noexcept { madi::bench::do_not_optimize!(integrate(f.w)); }
[[=madi::bench::Benchmark{"runtime_vs_static", "runtime_soa"}, =madi::bench::relative{"runtime_vs_static/static_soa"},
  =madi::bench::throughput{.items = iter_count}, =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void rvs_runtime_soa(runtime_fixture<reisa::layout::soa> &f) noexcept { madi::bench::do_not_optimize!(runtime_integrate_soa(f)); }

[[=madi::bench::Benchmark{"runtime_vs_static", "static_aos"}, =madi::bench::throughput{.items = iter_count},
  =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void rvs_static_aos(iter_fixture<reisa::layout::aos> &f) noexcept { madi::bench::do_not_optimize!(integrate(f.w)); }
[[=madi::bench::Benchmark{"runtime_vs_static", "runtime_aos"}, =madi::bench::relative{"runtime_vs_static/static_aos"},
  =madi::bench::throughput{.items = iter_count}, =madi::bench::forbid{madi::bench::allocate, madi::bench::io}]]
void rvs_runtime_aos(runtime_fixture<reisa::layout::aos> &f) noexcept { madi::bench::do_not_optimize!(runtime_integrate_aos(f)); }
}
