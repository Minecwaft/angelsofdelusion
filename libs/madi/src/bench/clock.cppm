export module madi.bench:clock;
import std;
import :api;
import hoshino;

export namespace madi::bench {
enum class clock_source : unsigned char { tsc, qpc };
struct clock_info {
    clock_source source;
    double frequency_hz;    // ticks per second of the active source
    double ns_per_tick;
    double overhead;        // mean ticks of one back-to-back read pair, subtracted once per epoch
    std::uint64_t quantum;  // smallest observed step of the source, in ticks (its real resolution)
    bool exact;             // TSC frequency read from Windows, not calibrated
    bool tsc_available;     // the processor has an invariant TSC
};
// The active clock. Valid from the start of main.
const clock_info &clock() noexcept;
// Switches the clock and recalibrates its overhead. Fails with clock_unavailable when the TSC is
// requested on a processor without an invariant TSC.
result<clock_info> use_clock(clock_source) noexcept;
}

namespace madi::bench::detail {
extern constinit clock_info active_clock;
std::uint64_t qpc_now() noexcept;

[[gnu::always_inline]] inline std::uint64_t tsc_begin() noexcept {
    __builtin_ia32_lfence();
    return __builtin_ia32_rdtsc();
}
[[gnu::always_inline]] inline std::uint64_t tsc_end() noexcept {
    unsigned processor;
    const auto t = __builtin_ia32_rdtscp(&processor);
    __builtin_ia32_lfence();
    return t;
}

// Raw ticks for `count` calls, including the read pair (see net()).
template <class F>
[[gnu::always_inline]] inline std::uint64_t epoch(F &fn, std::uint64_t count) noexcept(noexcept(fn())) {
    std::uint64_t elapsed;
    if (active_clock.source == clock_source::tsc) [[likely]] {
        const auto start = tsc_begin();
        for (; count; --count)
            fn();
        elapsed = tsc_end() - start;
    } else {
        const auto start = qpc_now();
        asm volatile("" ::: "memory");
        for (; count; --count)
            fn();
        asm volatile("" ::: "memory");
        elapsed = qpc_now() - start;
    }
    return elapsed;
}
[[gnu::always_inline]] inline double net(std::uint64_t raw) noexcept {
    const double v = static_cast<double>(raw) - active_clock.overhead;
    return v > 0.0 ? v : 0.0;
}
}

namespace madi::bench::detail {
std::uint64_t qpc_now() noexcept { return static_cast<std::uint64_t>(hoshino::clock::qpc()); }
constinit clock_info active_clock{clock_source::qpc, 0.0, 0.0, 0.0, 1, false, false};

// hoshino's calibrator, shared with doro: exact from Windows when QPC runs on the TSC, otherwise
// measured over 2 ms of spinning.
double tsc_frequency(bool &exact) noexcept {
    hoshino::clock::tsc_calibrator calibrator;
    const auto rate = calibrator.measure();
    exact = rate && rate->exact;
    return rate ? rate->hz : static_cast<double>(hoshino::clock::qpc_frequency());
}

// Include the actual epoch read pair when measuring clock overhead.
void calibrate_pairs(clock_info &c) noexcept {
    constexpr std::size_t n = 4096;
    std::array<std::uint64_t, n> deltas;
    auto nothing = []() noexcept {};
    for (auto &d : deltas)
        d = epoch(nothing, 0);
    std::ranges::sort(deltas);
    const std::size_t kept = n * 9 / 10;
    double sum = 0;
    std::uint64_t quantum = 0;
    for (std::size_t i = 0; i < kept; ++i) {
        sum += static_cast<double>(deltas[i]);
        if (deltas[i] && (!quantum || deltas[i] < quantum))
            quantum = deltas[i];
    }
    for (std::size_t i = 1; i < n && quantum; ++i)
        if (deltas[i] != deltas[i - 1])
            quantum = std::min(quantum, deltas[i] - deltas[i - 1]);
    c.overhead = sum / static_cast<double>(kept);
    c.quantum = quantum ? quantum : 1;
}
}

namespace madi::bench {
const clock_info &clock() noexcept { return detail::active_clock; }
result<clock_info> use_clock(clock_source source) noexcept {
    auto &c = detail::active_clock;
    c.tsc_available = hoshino::clock::invariant_tsc();
    if (source == clock_source::tsc && !c.tsc_available)
        return std::unexpected(error::clock_unavailable);
    c.source = source;
    c.frequency_hz =
        source == clock_source::tsc ? detail::tsc_frequency(c.exact) : static_cast<double>(hoshino::clock::qpc_frequency());
    if (source == clock_source::qpc)
        c.exact = true;
    c.ns_per_tick = 1e9 / c.frequency_hz;
    detail::calibrate_pairs(c);
    return c;
}
}
