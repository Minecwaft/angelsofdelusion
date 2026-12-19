export module madi.bench:stats;
import std;
import hoshino;
import :api;

export namespace madi::bench::stats {
// Bootstrap resamples are bounded so the medians fit on the stack.
inline constexpr std::size_t max_resamples = 4096;

// Median of `values`; reorders them. values is not empty.
constexpr double median(std::span<double> values) noexcept pre(!values.empty()) {
    const auto n = values.size(), mid = n / 2;
    std::ranges::nth_element(values, values.begin() + static_cast<std::ptrdiff_t>(mid));
    if (n % 2)
        return values[mid];
    const double upper = values[mid];
    const double lower = *std::ranges::max_element(values.first(mid));
    return std::midpoint(lower, upper);
}

// The p-quantile (0 <= p <= 1) of sorted values, by linear interpolation between order
// statistics (Hyndman-Fan type 7, the default of R and NumPy).
constexpr double quantile_sorted(std::span<const double> sorted, double p) noexcept pre(!sorted.empty() && p >= 0 && p <= 1) {
    const double h = (static_cast<double>(sorted.size()) - 1.0) * p;
    const auto lo = static_cast<std::size_t>(h);
    const auto hi = std::min(lo + 1, sorted.size() - 1);
    return sorted[lo] + (h - static_cast<double>(lo)) * (sorted[hi] - sorted[lo]);
}

struct interval {
    double low, high;
};

constexpr interval bootstrap_median(std::span<const double> values, std::size_t resamples, double level,
                                    std::uint64_t seed) noexcept
    pre(!values.empty() && values.size() <= max_epochs && level >= 0 && level <= 1) {
    std::array<double, max_epochs> draw{};
    std::array<double, max_resamples> medians{};
    const auto n = values.size();
    resamples = std::min(resamples, max_resamples);
    if (!resamples) {
        std::ranges::copy(values, draw.begin());
        const double m = median(std::span(draw).first(n));
        return {m, m};
    }
    hoshino::rng rng{seed}; // deterministic: the same data and seed give the same interval
    for (std::size_t r = 0; r < resamples; ++r) {
        for (std::size_t i = 0; i < n; ++i)
            draw[i] = values[rng.below(n)];
        medians[r] = median(std::span(draw).first(n));
    }
    const auto all = std::span(medians).first(resamples);
    std::ranges::sort(all);
    const double tail = (1.0 - level) / 2.0;
    return {quantile_sorted(all, tail), quantile_sorted(all, 1.0 - tail)};
}

struct description {
    double min, p05, median, p95, max, mean, mad;
    interval ci;                    // 95% bootstrap interval of the median
    std::uint32_t low_outliers, high_outliers; // outside Tukey's fences (1.5 IQR)
};
constexpr description describe(std::span<const double> samples, std::size_t resamples = 1000,
                               std::uint64_t seed = 0x6D756E63686B696Eu) noexcept pre(!samples.empty() && samples.size() <= max_epochs) {
    std::array<double, max_epochs> sorted{};
    const auto n = samples.size();
    const auto s = std::span(sorted).first(n);
    std::ranges::copy(samples, s.begin());
    std::ranges::sort(s);
    description d{};
    d.min = s.front();
    d.max = s.back();
    d.p05 = quantile_sorted(s, 0.05);
    d.median = quantile_sorted(s, 0.5);
    d.p95 = quantile_sorted(s, 0.95);
    double sum = 0;
    for (double v : s)
        sum += v;
    d.mean = sum / static_cast<double>(n);
    std::array<double, max_epochs> deviations{};
    for (std::size_t i = 0; i < n; ++i)
        deviations[i] = std::abs(s[i] - d.median);
    d.mad = median(std::span(deviations).first(n));
    const double q1 = quantile_sorted(s, 0.25), q3 = quantile_sorted(s, 0.75), fence = 1.5 * (q3 - q1);
    for (double v : s) {
        d.low_outliers += v < q1 - fence;
        d.high_outliers += v > q3 + fence;
    }
    d.ci = bootstrap_median(samples, resamples, 0.95, seed);
    return d;
}
}
