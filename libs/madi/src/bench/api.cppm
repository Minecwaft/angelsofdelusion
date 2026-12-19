export module madi.bench:api;
import std;
import hoshino;
import madi;

namespace madi::bench::detail {
using hoshino::reflection::reject;
using hoshino::reflection::name_of;
using hoshino::reflection::check_effects;
consteval void check_benchmark(std::meta::info fn);
}

export namespace madi::bench {
// The text reported for an error. Every enumerator of `error` carries one; message() is
// generated from them, so a new error cannot be added without its text.
using hoshino::describe;
enum class error : unsigned char {
    zero_iterations [[=describe{"iterations must be positive"}]],
    zero_batch [[=describe{"batch must be positive"}]],
    zero_epochs [[=describe{"epochs must be positive"}]],
    too_many_epochs [[=describe{"epochs exceed madi::bench::max_epochs"}]],
    nonpositive_time [[=describe{"minimum time must be positive"}]],
    unreachable_duration [[=describe{"the epoch count overflowed before reaching the minimum time"}]],
    clock_unavailable [[=describe{"the processor has no invariant TSC"}]],
    invalid_time_bounds [[=describe{"maximum time must not be below the minimum time"}]],
    too_many_resamples [[=describe{"resamples exceed madi::bench::stats::max_resamples"}]],
    invalid_target [[=describe{"target relative MAD must be finite and non-negative"}]],
    counters_unavailable [[=describe{"Windows refused thread profiling or the thread cycle counter"}]],
    scope_running [[=describe{"the counter scope is already running"}]],
    scope_not_running [[=describe{"the counter scope was not started"}]],
};
constexpr std::string_view message(error e) noexcept {
    return hoshino::enum_description(e, "unknown madi.bench error");
}
template <class T> using result = hoshino::result<T, error>;

// Measured epochs are kept on the stack, so their count is bounded.
inline constexpr std::size_t max_epochs = 255;

// fixed{n}: exactly n calls between one pair of clock reads.
struct fixed {
    std::uint64_t iterations;
};
struct adaptive {
    std::size_t epochs = 15;
    std::chrono::nanoseconds min_time = std::chrono::milliseconds(1);
    std::chrono::nanoseconds max_time = std::chrono::seconds(1);
    std::size_t warmup = 1;
    double target_rel_mad = 0.0;
    std::size_t resamples = 1000; // bootstrap resamples for the median's CI; 0 skips it
};

struct sample {
    double ns_per_op;     // median over epochs
    double mad_ns_per_op; // median absolute deviation over epochs
    std::uint64_t iterations_per_epoch, measured_iterations;
    std::size_t epochs;
    double overhead_ns;   // clock-pair cost subtracted from each epoch before dividing
    double min_ns, mean_ns, p05_ns, p95_ns, max_ns;
    double ci_low_ns, ci_high_ns;                // 95% bootstrap interval of the median
    std::uint32_t low_outliers, high_outliers;   // epochs outside Tukey's fences
    std::size_t warmup_epochs;
};

struct pair_sample {
    sample baseline, subject;
    double ratio, ratio_ci_low, ratio_ci_high;
};

struct Benchmark {
    std::string_view group;
    std::string_view name;
    consteval Benchmark(std::string_view g, std::string_view n)
        : group(std::define_static_string(g)), name(std::define_static_string(n)) {}
    consteval void on_function_defined(std::meta::info fn) const {
        if (group.empty() || name.empty())
            detail::reject("madi benchmark requires a group and name", fn);
        detail::check_benchmark(fn);
    }
};
// Shared annotation identities let the runner and benchmark use the same row tables.
using madi::cases, madi::types, madi::tag;
using madi::effect_class, madi::forbid;
using enum effect_class;
// [[=madi::bench::throughput{.items = 1, .bytes = 64}]]: work per call. Reporters print rates.
struct throughput {
    std::uint64_t items = 0, bytes = 0;
};
// [[=madi::bench::relative{"group/base"}]]: measure this case interleaved with another case and
// report the ratio of their medians (measure_pair). The baseline must exist in the runner.
struct relative {
    const char *baseline;
    consteval relative(std::string_view b) : baseline(std::define_static_string(b)) {}
};
// A subcommand a runner handles itself: `runner SPELLING ...` calls `function` instead of the benchmark runner.
struct command {
    const char *spelling;
    std::meta::info function;
};
struct runner {
    std::vector<std::meta::info> reporters{};
    // Subcommands handled before the runner's own options.
    std::vector<command> commands{};
};

struct case_info {
    const char *name;
    std::uint32_t index;
    std::uint32_t tag_count;
    const char *const *tags;
    std::uint64_t items, bytes; // throughput{} per call; 0 when absent
    const char *baseline;       // relative{} target, or nullptr
    std::span<const char *const> tag_list() const noexcept { return {tags, tag_count}; }
};
// Report a change only when the median confidence intervals do not overlap.
enum class verdict : unsigned char { unchanged, faster, slower, missing };
struct baseline_delta {
    double baseline_ns; // the saved median
    double ratio;       // current / saved
    verdict outcome;
};
inline constexpr double regression_guard = 1.03;
struct summary {
    std::uint64_t measured, failed, regressions;
};
}

namespace madi::bench::detail {
using hoshino::reflection::annotations_from;
// The signature rules shared by the declaration hook and the generator. `row` reflects the row
// type of a cases{} annotation, or is null.
consteval void check_signature(std::meta::info fn, std::meta::info rows) {
    if (std::meta::is_declared_consteval(fn)) reject("madi benchmark must be callable at runtime", fn);
    hoshino::reflection::check_signature(fn, rows, {
        "madi benchmark requires a non-deleted void() function, a fixture reference or args parameters",
        "madi::bench::cases rows do not match the benchmark's parameters",
        "a madi.bench fixture must be default-constructible"});
}
consteval void check_benchmark(std::meta::info fn) {
    using namespace std::meta;
    if (is_function_template(fn))
        return; // checked per type by the generator
    auto rows = annotations_from(fn, ^^madi::cases);
    if (rows.size() > 1)
        reject("a madi benchmark takes at most one args annotation", fn);
    check_signature(fn, rows.empty() ? info{} : template_arguments_of(type_of(rows[0]))[0]);
}
}
