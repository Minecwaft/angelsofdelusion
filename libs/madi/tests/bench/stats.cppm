export module madi_bench_tests.stats;
import madi.bench;
import madi;

export namespace tests::stats {
namespace s = madi::bench::stats;

[[=madi::Suite{"stats", "median of odd and even counts"}, =madi::constant]] constexpr void median() {
    std::array<double, 4> even{2, 8, 4, 6};
    std::array<double, 3> odd{2, 9, 3};
    madi::EXPECT!(s::median(even) == 5.0);
    madi::EXPECT!(s::median(odd) == 3.0);
}

[[=madi::Suite{"stats", "type 7 quantiles"}, =madi::constant]] constexpr void quantiles() {
    constexpr std::array<double, 5> sorted{10, 20, 30, 40, 50};
    madi::EXPECT!(s::quantile_sorted(sorted, 0.0) == 10.0);
    madi::EXPECT!(s::quantile_sorted(sorted, 1.0) == 50.0);
    madi::EXPECT!(s::quantile_sorted(sorted, 0.5) == 30.0);
    madi::EXPECT!(s::quantile_sorted(sorted, 0.25) == 20.0);
    madi::EXPECT!(s::quantile_sorted(sorted, 0.05) == 12.0); // h = 0.2 between 10 and 20
}

[[=madi::Suite{"stats", "describe a known sample"}, =madi::constant]] constexpr void describe() {
    constexpr std::array<double, 10> data{9, 1, 8, 2, 7, 3, 6, 4, 5, 100};
    constexpr auto d = s::describe(data, 0);
    madi::EXPECT!(d.min == 1.0);
    madi::EXPECT!(d.max == 100.0);
    madi::EXPECT!(d.median == 5.5);
    madi::EXPECT!(d.mean == 14.5);
    madi::EXPECT!(d.mad == 2.5);
    madi::EXPECT!(d.low_outliers == 0u);
    madi::EXPECT!(d.high_outliers == 1u);
    madi::EXPECT!(d.ci.low == 5.5); // resamples = 0: the empty interval at the median
    madi::EXPECT!(d.ci.high == 5.5);
}

[[=madi::Suite{"stats", "bootstrap interval brackets the median and is deterministic"}, =madi::constant]]
constexpr void bootstrap() {
    constexpr std::array<double, 15> data{3.1, 3.0, 3.2, 2.9, 3.05, 3.15, 2.95, 3.1, 3.0, 3.3, 2.8, 3.05, 3.0, 3.1, 2.9};
    constexpr auto a = s::bootstrap_median(data, 500, 0.95, 42);
    constexpr auto b = s::bootstrap_median(data, 500, 0.95, 42);
    madi::EXPECT!(a.low == b.low);
    madi::EXPECT!(a.high == b.high);
    madi::EXPECT!(a.low <= 3.05);
    madi::EXPECT!(a.high >= 3.05);
    madi::EXPECT!(a.low >= 2.8);
    madi::EXPECT!(a.high <= 3.3);
}
}
