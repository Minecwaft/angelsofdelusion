export module madi.bench:report;
import std;
import hoshino;
import :api;
import :clock;
import :counters;

export namespace madi::bench {
// Where a reporter writes: standard output or the --output file, opened by the runtime.
// Reporters never open files themselves.
class sink {
  public:
    constexpr sink() noexcept = default;
    constexpr explicit sink(void *handle) noexcept : handle_(handle) {}
    bool write(std::string_view text) const noexcept;

  private:
    void *handle_ = nullptr;
};
// What the run was measured on, for the report header (console) and comment lines (csv).
struct environment {
    std::string_view processor; // CPUID brand string
    std::string_view compiler;  // __VERSION__ of the compiler that built madi.bench
    clock_info clock;
    std::int32_t cpu;           // --cpu, or -1 when the thread is not pinned
    bool counters;              // --counters
    bool allocations_tracked;   // madi::alloc is linked
};
struct run_info {
    std::size_t total; // cases selected for this run (times --repeat)
    sink out;
    environment env;
};
// Per-case data beyond the measurement, each present only when requested.
struct case_extras {
    std::optional<counts> counters;         // --counters: the measured epochs only
    std::optional<baseline_delta> baseline; // --baseline
};

struct [[=hoshino::interface_ref{"reporter_ref"}]] reporter_protocol {
    bool start(const run_info &) noexcept;
    void case_ended(const case_info &, const sample &, const case_extras &) noexcept;
    // A relative{} case: the interleaved pair instead of a single sample.
    void case_compared(const case_info &, const pair_sample &,
                       const case_extras &) noexcept;
    void case_failed(const case_info &, error) noexcept;
    bool finish(const summary &) noexcept;
};

using hoshino::text_buffer;

class console_reporter {
  public:
    static constexpr std::string_view name = "console";
    bool start(const run_info &) noexcept;
    void case_ended(const case_info &, const sample &, const case_extras &) noexcept;
    void case_compared(const case_info &, const pair_sample &, const case_extras &) noexcept;
    void case_failed(const case_info &, error) noexcept;
    bool finish(const summary &) noexcept;

  private:
    bool flush() noexcept;
    void line(const case_info &, const sample &, const pair_sample *, const case_extras &) noexcept;
    sink out_{};
    bool bad_ = false;
};

struct csv_row {
    std::string_view name;
    double ns_per_op, mad_ns_per_op, ci_low_ns, ci_high_ns, min_ns, mean_ns, p05_ns, p95_ns, max_ns;
    std::uint64_t epochs, iterations_per_epoch, measured_iterations, warmup_epochs;
    double overhead_ns;
    std::uint64_t low_outliers, high_outliers;
    double items_per_second, bytes_per_second;
    std::string_view relative_to;
    double ratio, ratio_ci_low, ratio_ci_high;
    std::int64_t allocations, frees, allocated_bytes, context_switches, thread_cycles; // -1: not requested
    double baseline_ns, baseline_ratio;
    std::string_view verdict;
    double paired_ns, paired_mad_ns, paired_p95_ns;
};
class csv_reporter {
  public:
    static constexpr std::string_view name = "csv";
    bool start(const run_info &) noexcept;
    void case_ended(const case_info &, const sample &, const case_extras &) noexcept;
    void case_compared(const case_info &, const pair_sample &, const case_extras &) noexcept;
    void case_failed(const case_info &, error) noexcept;
    bool finish(const summary &) noexcept;

  private:
    void row(const csv_row &) noexcept;
    sink out_{};
    bool bad_ = false;
};
}
