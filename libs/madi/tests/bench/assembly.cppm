export module madi_bench_tests.assembly;
import madi.bench;
import madi;

export namespace tests::assembly {
struct record {
    std::uint64_t a, b, c;
};
}

export extern "C" [[gnu::noipa, gnu::used]] double madi_bench_asm_minimal(std::uint64_t n, std::uint64_t seed) noexcept {
    auto r = madi::bench::measure(
        [&]() noexcept {
            ++seed;
            madi::bench::do_not_optimize!(seed);
        },
        madi::bench::fixed{n});
    return r ? r->ns_per_op : -1.0;
}
export extern "C" [[gnu::noipa, gnu::used]] double madi_bench_asm_aggregate(std::uint64_t n,
                                                                    tests::assembly::record r) noexcept {
    auto s = madi::bench::measure(
        [&]() noexcept {
            ++r.b;
            madi::bench::do_not_optimize!(r);
        },
        madi::bench::fixed{n});
    return s ? s->ns_per_op : -1.0;
}

export namespace tests::assembly {
[[=madi::Suite{"assembly", "inspected workloads run"}]] void workloads() {
    madi::EXPECT!(madi_bench_asm_minimal(1000, 42) > 0.0);
    madi::EXPECT!(madi_bench_asm_aggregate(1000, {1, 2, 3}) > 0.0);
}
}
