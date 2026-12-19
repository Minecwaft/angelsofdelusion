module madi.bench:state;
import hoshino;
import std;
import :api;
import :clock;
import :counters;
import :report;
import :discover;

namespace madi::bench::detail {
using hoshino::cli::flag;
// --profile NAME ITERATIONS: worker mode for external profilers; reports a QPC interval.
struct profile_spec {
    std::string_view name;
    std::uint64_t iterations;
};
struct options {
    [[=flag{"--help", "", "print this text"}]] bool help = false;
    [[=flag{"--list", "", "print the selected case names and exit"}]] bool list = false;
    [[=flag{"--case", "NAME", "select exactly one case"}]] std::optional<std::string_view> exact{};
    [[=flag{"--filter", "GLOB", "select names matching GLOB (* and ?), repeatable; a leading - excludes"}]]
    std::vector<std::string_view> filter{};
    [[=flag{"--tag", "TAG", "select cases carrying any TAG, repeatable"}]] std::vector<std::string_view> tag{};
    [[=flag{"--exclude-tag", "TAG", "skip cases carrying TAG, repeatable"}]] std::vector<std::string_view> exclude_tag{};
    [[=flag{"--repeat", "N", "measure each selected case N times"}]] std::optional<std::uint64_t> repeat{};
    [[=flag{"--iterations", "N", "time one epoch of exactly N calls instead of sampling"}]]
    std::optional<std::uint64_t> iterations{};
    [[=flag{"--epochs", "N", "measured epochs per case (default 15)"}]] std::optional<std::uint64_t> epochs{};
    [[=flag{"--min-time", "US", "minimum epoch length in microseconds (default 1000)"}]]
    std::optional<std::uint64_t> min_time_us{};
    [[=flag{"--max-time", "MS", "time budget of the --target-mad rule in milliseconds"}]]
    std::optional<std::uint64_t> max_time_ms{};
    [[=flag{"--warmup", "N", "discarded epochs before measuring (default 1)"}]] std::optional<std::uint64_t> warmup{};
    [[=flag{"--target-mad", "PERCENT", "add epochs until MAD/median is at most PERCENT"}]]
    std::optional<double> target_mad_percent{};
    [[=flag{"--clock", "tsc|qpc", "the epoch clock (default tsc)"}]] std::optional<clock_source> clock{};
    [[=flag{"--cpu", "N", "pin the measuring thread to logical processor N and raise its priority"}]]
    std::optional<std::uint64_t> cpu{};
    [[=flag{"--counters", "", "report allocations, context switches and thread cycles per case"}]]
    bool counters = false;
    [[=flag{"--reporter", "NAME", "console (default) or csv, or a reporter compiled into the runner"}]]
    std::string_view reporter{};
    [[=flag{"--output", "PATH", "write the report to PATH instead of standard output"}]] std::string_view output{};
    [[=flag{"--save-baseline", "PATH", "save every case's median and interval to PATH"}]]
    std::optional<std::string_view> save_baseline{};
    [[=flag{"--baseline", "PATH", "compare with a saved baseline; exit 1 on a regression"}]]
    std::optional<std::string_view> baseline{};
    [[=flag{"--profile", "NAME N", "worker mode: N calls of NAME on a new thread, then MADI_BENCH_WORKER"}]]
    std::optional<profile_spec> profile{};
};

// The outcome of the case that just ran, held until its counters stop so that every reporter
// receives the measurement and its extras together.
enum class outcome : unsigned char { none, single, pair, failed };
struct run_state {
    reporter_ref out{};
    const program *active_program{};
    std::uint64_t measured = 0, failed = 0, regressions = 0;
    outcome kind = outcome::none;
    sample single{};
    pair_sample pair{};
    error failure{};
};
extern run_state state;
}
