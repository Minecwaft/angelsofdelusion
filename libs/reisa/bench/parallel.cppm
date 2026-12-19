export module reisa_bench.parallel;
import std;
import madi.bench;
import reisa;
import hoshino;
import reisa_bench.iteration;

export namespace reisa_bench {
inline constexpr std::uint32_t parallel_count = 1u << 20;

template <std::uint32_t Threads, bool CpuSets = false> struct parallel_fixture {
    iter_world<reisa::layout::soa> w = std::move(*iter_world<reisa::layout::soa>::open({.capacity = parallel_count, .max_tables = 4}));
    std::unique_ptr<hoshino::executor> ex = std::move(*hoshino::executor::open(
        CpuSets ? hoshino::executor_options{.workers = Threads - 1, .cpus = hoshino::cpu_placement::physical_cores}
                : hoshino::executor_options{.workers = Threads - 1, .first_cpu = 4, .cpu_stride = 2}));
    parallel_fixture() {
        for (std::uint32_t i = 0; i < parallel_count; ++i)
            (void)w.spawn(init_t(i), init_v(i));
    }
};

template <std::uint32_t Threads, bool CpuSets> inline float parallel_step(parallel_fixture<Threads, CpuSets> &f) noexcept {
    f.w.template query<reisa::write<Transform>, reisa::read<Velocity>>().par_each_chunk(
        *f.ex, [](auto t, auto v, std::size_t n) noexcept {
            for (std::size_t i = 0; i < n; ++i) {
                float x = t.x[i];
                const float vx = v.vx[i];
                for (int k = 0; k < 512; ++k)
                    x = x * 0.999f + vx * 0.001f;
                t.x[i] = x;
            }
        });
    return 0.0f;
}

[[=madi::bench::Benchmark{"parallel_scaling", "reisa_1"}, =madi::bench::throughput{.items = parallel_count}]]
void parallel_1(parallel_fixture<1> &f) noexcept { madi::bench::do_not_optimize!(parallel_step(f)); }
[[=madi::bench::Benchmark{"parallel_scaling", "reisa_2"}, =madi::bench::relative{"parallel_scaling/reisa_1"},
  =madi::bench::throughput{.items = parallel_count}]]
void parallel_2(parallel_fixture<2> &f) noexcept { madi::bench::do_not_optimize!(parallel_step(f)); }
[[=madi::bench::Benchmark{"parallel_scaling", "reisa_4"}, =madi::bench::relative{"parallel_scaling/reisa_1"},
  =madi::bench::throughput{.items = parallel_count}]]
void parallel_4(parallel_fixture<4> &f) noexcept { madi::bench::do_not_optimize!(parallel_step(f)); }
[[=madi::bench::Benchmark{"parallel_scaling", "reisa_8"}, =madi::bench::relative{"parallel_scaling/reisa_1"},
  =madi::bench::throughput{.items = parallel_count}]]
void parallel_8(parallel_fixture<8> &f) noexcept { madi::bench::do_not_optimize!(parallel_step(f)); }
[[=madi::bench::Benchmark{"parallel_scaling", "reisa_4_cpusets"}, =madi::bench::relative{"parallel_scaling/reisa_1"},
  =madi::bench::throughput{.items = parallel_count}]]
void parallel_4_sets(parallel_fixture<4, true> &f) noexcept { madi::bench::do_not_optimize!(parallel_step(f)); }
[[=madi::bench::Benchmark{"parallel_scaling", "reisa_8_cpusets"}, =madi::bench::relative{"parallel_scaling/reisa_1"},
  =madi::bench::throughput{.items = parallel_count}]]
void parallel_8_sets(parallel_fixture<8, true> &f) noexcept { madi::bench::do_not_optimize!(parallel_step(f)); }
}
