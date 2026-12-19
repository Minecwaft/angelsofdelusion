module;
#include <windows.h>
#include <dwmapi.h>
#include <cpuid.h>
export module hoshino:clock;
import std;
import std.effects.win32;
import :result;
import :win32;
import :platform;
import :binary;

namespace hoshino::clock::detail {
namespace checked {}
constexpr win32::adapter timers[]{
    {^^::CreateWaitableTimerExW}, {^^::SetWaitableTimerEx},
    {^^::DwmGetCompositionTimingInfo},
};
consteval { win32::inject_checked(^^checked,timers); }
}

export namespace hoshino::clock {
using win32::owned_handle;
inline owned_handle make_timer() noexcept {
    return owned_handle{detail::checked::CreateWaitableTimerExW(nullptr,nullptr,
        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_MODIFY_STATE|SYNCHRONIZE).value_or(nullptr)};
}
inline result<void> arm_timer(void *timer,std::int64_t due_100ns) noexcept {
    LARGE_INTEGER due{};
    due.QuadPart=due_100ns;
    return detail::checked::SetWaitableTimerEx(timer,&due,0,nullptr,nullptr,nullptr,0);
}
}

namespace hoshino::clock::detail {
// KUSER_SHARED_DATA is mapped read-only at the same address in every process. The QPC fields
// have been at these offsets since Windows 10 (phnt ntexapi.h); each member's annotation names
// its offset and read_shared() reflects the struct to load every field.
using hoshino::at;
struct kuser_qpc {
    [[=at{0x300}]] std::int64_t frequency; // QpcFrequency
    [[=at{0x3B8}]] std::uint64_t bias;     // QpcBias
    [[=at{0x3C6}]] std::uint8_t bypass;    // QpcData.QpcBypassEnabled
    [[=at{0x3C7}]] std::uint8_t shift;     // QpcData.QpcShift
};
inline constexpr std::uintptr_t kuser_shared_data = 0x7FFE0000;
// SHARED_GLOBAL_FLAGS_QPC_BYPASS_*: user-mode QPC reads the TSC; the HV page variant scales it.
inline constexpr std::uint8_t qpc_bypass_enabled = 0x01, qpc_bypass_hv_page = 0x02;
template <class T> T read_shared() noexcept {
    T value{};
    template for (constexpr auto f : std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unprivileged())) {
        constexpr auto offset = std::meta::annotation_of<at>(f)->offset;
        using F = typename [:std::meta::type_of(f):];
        static_assert(offset + sizeof(F) <= 0x1000, "KUSER_SHARED_DATA is one page");
        value.[:f:] = *reinterpret_cast<const volatile F *>(kuser_shared_data + offset);
    }
    return value;
}
}

export namespace hoshino::clock {
// QueryPerformanceCounter and its frequency; neither can fail on Windows XP and later.
inline std::int64_t qpc() noexcept {
    LARGE_INTEGER v;
    QueryPerformanceCounter(&v);
    return v.QuadPart;
}
inline std::int64_t qpc_frequency() noexcept {
    LARGE_INTEGER v;
    QueryPerformanceFrequency(&v);
    return v.QuadPart;
}

// Share one QPC origin across all consumers to keep timestamps comparable.
inline std::int64_t origin() noexcept {
    static const std::int64_t at = qpc();
    return at;
}
constexpr std::uint64_t ticks_to_ns(std::uint64_t ticks, std::uint64_t frequency) noexcept pre(frequency != 0) {
    return static_cast<std::uint64_t>(static_cast<unsigned __int128>(ticks) * 1'000'000'000u / frequency);
}
constexpr std::uint64_t ticks_to_us(std::uint64_t ticks, std::uint64_t frequency) noexcept pre(frequency != 0) {
    return static_cast<std::uint64_t>(static_cast<unsigned __int128>(ticks) * 1'000'000u / frequency);
}
// A QPC value as microseconds since origin() (0 for earlier values).
inline std::uint64_t to_origin_us(std::int64_t qpc_value) noexcept {
    static const auto frequency = static_cast<std::uint64_t>(qpc_frequency());
    const auto o = origin();
    if (qpc_value <= o)
        return 0;
    const auto d = static_cast<std::uint64_t>(qpc_value - o);
    return ticks_to_us(d, frequency);
}
inline std::uint64_t since_origin_us() noexcept { return to_origin_us(qpc()); }

// The processor has an invariant TSC and RDTSCP.
inline bool invariant_tsc() noexcept {
    unsigned a, b, c, d;
    return __get_cpuid(0x80000007, &a, &b, &c, &d) && (d & (1u << 8)) && // invariant TSC
           __get_cpuid(0x80000001, &a, &b, &c, &d) && (d & (1u << 27));  // rdtscp
}

struct clock_sample {
    std::uint64_t tick;
    std::int64_t qpc;
    std::uint64_t spread;
};
inline clock_sample sample_clock() noexcept {
    clock_sample best{0, 0, std::numeric_limits<std::uint64_t>::max()};
    for (int i = 0; i < 12; ++i) {
        __builtin_ia32_lfence();
        const auto a = __builtin_ia32_rdtsc();
        __builtin_ia32_lfence();
        const auto q = qpc();
        unsigned processor;
        const auto b = __builtin_ia32_rdtscp(&processor);
        __builtin_ia32_lfence();
        if (b - a < best.spread)
            best = {a + (b - a) / 2, q, b - a};
    }
    return best;
}

// When user-mode QPC reads the TSC directly, Windows defines QPC = (TSC + bias) >> shift, so the
// TSC frequency is exactly qpc_frequency() << shift and no calibration is needed. Present only
// when KUSER_SHARED_DATA says so and a fresh sample agrees within its spread.
struct tsc_mapping {
    clock_sample at;    // the sample that confirmed the mapping
    std::uint64_t bias; // QpcBias
    int shift;          // QpcShift
};
inline std::optional<tsc_mapping> exact_tsc() noexcept {
    const auto k = detail::read_shared<detail::kuser_qpc>();
    if (!(k.bypass & detail::qpc_bypass_enabled) || (k.bypass & detail::qpc_bypass_hv_page) || k.shift > 31 ||
        k.frequency != qpc_frequency())
        return std::nullopt;
    const auto s = sample_clock();
    const auto predicted = static_cast<std::int64_t>((s.tick + k.bias) >> k.shift);
    const auto tolerance = static_cast<std::int64_t>((s.spread >> k.shift) + 1);
    if (std::abs(predicted - s.qpc) > tolerance)
        return std::nullopt;
    return tsc_mapping{s, k.bias, k.shift};
}

// The TSC frequency measured between two samples (`last` after `first`). A sub-tick QPC rounding
// error in a short calibration would accumulate over long sessions, so a nearby whole MHz is used
// when it lies inside the measurement's uncertainty.
inline double calibrated_tsc_hz(const clock_sample &first, const clock_sample &last,
                                std::int64_t qpc_hz) noexcept pre(last.qpc > first.qpc && last.tick > first.tick) {
    const double hz = static_cast<double>(last.tick - first.tick) * static_cast<double>(qpc_hz) /
                      static_cast<double>(last.qpc - first.qpc);
    const double nominal = std::round(hz / 1e6) * 1e6;
    const double uncertainty =
        hz * (2.0 / static_cast<double>(last.qpc - first.qpc) +
              static_cast<double>(last.spread + first.spread) / static_cast<double>(last.tick - first.tick));
    return nominal > 0 && std::abs(nominal - hz) <= uncertainty ? nominal : hz;
}
}

export namespace hoshino::clock {
// The TSC frequency and an anchor pairing a TSC value with the QPC value it corresponds to. With an
// exact mapping (exact_tsc) the anchor's QPC is (tick + bias) >> shift, otherwise the sampled QPC.
struct tsc_rate {
    double hz;           // TSC ticks per second
    clock_sample anchor; // the sample the rate was confirmed or finished with
    double anchor_qpc;   // the QPC value at anchor.tick
    bool exact;          // read from Windows, not calibrated
};
class tsc_calibrator {
    clock_sample first_{};
    std::int64_t qpc_hz_ = qpc_frequency();
public:
    std::optional<tsc_rate> start() noexcept {
        if (const auto m = exact_tsc()) {
            const double scale = std::ldexp(1.0, -m->shift); // QPC ticks per TSC tick
            return tsc_rate{std::ldexp(double(qpc_hz_), m->shift), m->at, double(m->at.tick + m->bias) * scale, true};
        }
        first_ = sample_clock();
        return std::nullopt;
    }
    // QPC ticks since start() took its sample.
    std::int64_t elapsed() const noexcept { return qpc() - first_.qpc; }
    // Empty when no time has passed between the samples.
    std::optional<tsc_rate> finish() const noexcept {
        const auto last = sample_clock();
        if (last.qpc <= first_.qpc || last.tick <= first_.tick) return std::nullopt;
        return tsc_rate{calibrated_tsc_hz(first_, last, qpc_hz_), last, double(last.qpc), false};
    }
    // start(), then finish() after `interval` QPC ticks (2 ms by default) of spinning.
    std::optional<tsc_rate> measure(std::int64_t interval = 0) noexcept {
        if (auto exact = start()) return exact;
        const auto until = first_.qpc + (interval ? interval : qpc_hz_ / 500);
        while (qpc() < until) __builtin_ia32_pause();
        return finish();
    }
};

// Service workers can wait between polls without changing the system timer resolution or spinning
// for the render pacer's final fraction of a millisecond.
class service_timer {
    owned_handle timer_ = make_timer();
public:
    service_timer() noexcept = default;
    service_timer(const service_timer &) = delete;
    void wait(std::chrono::microseconds delay) const noexcept {
        if (delay.count() <= 0) return;
        const auto due = -std::min<std::int64_t>(delay.count(), std::numeric_limits<std::int64_t>::max() / 10) * 10;
        if (!timer_ || !arm_timer(timer_.get(), due) || WaitForSingleObject(timer_.get(), INFINITE) != WAIT_OBJECT_0)
            std::this_thread::sleep_for(delay);
    }
};

// Predict a single refresh even when DWM's sample is many periods old or ahead. Treat sub-period
// jitter around the previous target as the same refresh.
constexpr std::uint64_t next_vblank(std::uint64_t sample, std::uint64_t period, std::uint64_t now,
                                    std::uint64_t previous) noexcept {
    if (!period) return 0;
    const auto floor = previous ? std::max(now, previous + period / 2) : now;
    if (sample <= floor) return floor + period - (floor - sample) % period;
    return floor + 1 + (sample - floor - 1) % period;
}

// Integer phase accumulator. A late wake skips deadlines without shifting the cadence.
struct frame_deadline {
    std::uint64_t next{}, remainder{};
    std::uint64_t advance(std::uint64_t now, std::uint64_t frequency, unsigned rate) noexcept {
        if (!rate || !frequency) { *this = {}; return now; }
        if (!next || (now > next && now - next > frequency)) { next = now; remainder = 0; }
        if (next <= now) {
            auto count = 1 + (now - next) * rate / frequency;
            auto delta = count * frequency + remainder;
            next += delta / rate;
            remainder = delta % rate;
            if (next <= now) { remainder += frequency; next += remainder / rate; remainder %= rate; }
        }
        return next;
    }
};
// Paces presentation to the compositor's vblank (or a fixed rate) with a waitable timer and a short
// final spin. Headless: it takes the window as surface_handles and only queries its monitor.
class frame_pacer {
    using ticks = std::uint64_t;
    frame_deadline fixed_{};
    owned_handle timer_ = make_timer();
    HMONITOR monitor_{};
    bool compatible_{};
    ticks frequency_ = ticks(qpc_frequency()), last_{}, budget_ = frequency_ / 1000;

    static bool same_refresh(HMONITOR monitor) noexcept {
        MONITORINFOEXW info{};
        if (!hoshino::win32::query_monitor_info(monitor, &info)) return false;
        if (info.dwFlags & MONITORINFOF_PRIMARY) return true;
        DEVMODEW primary{}, other{};
        return hoshino::win32::enum_display_settings(nullptr, &primary) &&
               hoshino::win32::enum_display_settings(info.szDevice, &other) &&
               primary.dmDisplayFrequency > 1 && primary.dmDisplayFrequency == other.dmDisplayFrequency;
    }
    bool sleep_until(ticks deadline) const noexcept {
        const ticks spin = frequency_ * 350 / 1'000'000;
        const auto now = ticks(qpc());
        if (deadline > now + spin) {
            const auto due = -std::int64_t((deadline - now - spin) * 10'000'000 / frequency_);
            if (due < 0 && (!arm_timer(timer_.get(), due) || WaitForSingleObject(timer_.get(), INFINITE) != WAIT_OBJECT_0))
                return false;
        }
        while (ticks(qpc()) < deadline) __builtin_ia32_pause();
        return true;
    }
public:
    frame_pacer() noexcept = default;
    frame_pacer(const frame_pacer &) = delete;
    frame_pacer &operator=(const frame_pacer &) = delete;
    void reset(ticks previous_start = 0, unsigned rate = 0) noexcept {
        fixed_ = {};
        if (previous_start && rate) fixed_.advance(previous_start, frequency_, rate);
        last_ = 0;
        budget_ = frequency_ / 1000;
        monitor_ = nullptr;
    }
    // Called before sampling input. An unseeded first frame is due immediately.
    void limit(unsigned rate) noexcept {
        if (!rate) { fixed_ = {}; return; }
        auto now = ticks(qpc());
        if (fixed_.next > now && (!timer_ || !sleep_until(fixed_.next))) {
            auto current = ticks(qpc());
            if (current < fixed_.next)
                std::this_thread::sleep_for(std::chrono::nanoseconds((fixed_.next - current) * 1'000'000'000 / frequency_));
        }
        fixed_.advance(ticks(qpc()), frequency_, rate);
    }
    // A false result delegates pacing to the swapchain. Times are QPC counts.
    bool pace(surface_handles window, ticks cpu, ticks gpu = 0) noexcept {
        if (!timer_) return false;
        auto monitor = hoshino::win32::nearest_monitor(reinterpret_cast<HWND>(window.window));
        if (!monitor) { reset(); return false; }
        if (*monitor != monitor_) {
            reset();
            monitor_ = *monitor;
            compatible_ = same_refresh(monitor_);
        }
        if (!compatible_) return false;
        DWM_TIMING_INFO info{};
        if (!detail::checked::DwmGetCompositionTimingInfo(nullptr, &info) || !info.qpcVBlank ||
            !info.qpcRefreshPeriod || info.qpcRefreshPeriod > frequency_) {
            reset();
            return false;
        }
        const ticks period = info.qpcRefreshPeriod;
        const ticks margin = frequency_ / (gpu ? 2000 : 1000);
        const auto needed = std::min(period, (last_ ? cpu + gpu : 0) + margin);
        budget_ = std::clamp((budget_ * 63 + needed) / 64, needed, period);
        last_ = next_vblank(info.qpcVBlank, period, ticks(qpc()), last_);
        if (last_ > budget_ && !sleep_until(last_ - budget_)) { reset(); return false; }
        return true;
    }
};
}
