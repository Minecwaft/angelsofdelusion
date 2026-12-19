module;
#include <windows.h>
#include <x86intrin.h>
#include <cstdio>
export module doro_bench.adapter;
import std;
import doro;

export namespace bench {
struct stamp {
    std::uint64_t tick;
    unsigned cpu;
};
inline stamp timestamp() {
    unsigned cpu;
    const auto value = __rdtscp(&cpu);
    _mm_lfence();
    return {value, cpu};
}
inline constexpr int full_buffering = _IOFBF;
inline std::FILE* errors() { return stderr; }
inline std::FILE* output() { return stdout; }
struct Transform {
    float x, y, z;
};
const char *library();
const char *clock_name();
std::uint64_t process_cpu_ns();
void *make_timer();
void close_timer(void *);
void park_timer(void *, std::int64_t ns);
struct settings {
    unsigned ring_kib = 64, drain_quota = 64, idle_ms = 1;
};
bool start(const char *path, settings options);
// Blocks until the logger's clock reached its steady state (doro: the async QPC->TSC upgrade).
void settle();
void warm(unsigned producer);
bool flush();
bool stop();
void disabled(unsigned producer, unsigned sequence);
void scalar(unsigned producer, unsigned sequence);
// Three named values, one of them a compile-time constant (folded into the call site by doro).
void constant(unsigned producer, unsigned sequence);
void copied(unsigned producer, unsigned sequence, std::string_view text);
void transform(unsigned producer, unsigned sequence, const Transform &position);
bool counted_event(unsigned producer, unsigned sequence, std::string_view text, const Transform &position);
std::string_view render_rich(unsigned sequence, float value);
bool counts_match(std::uint64_t written, std::uint64_t lost, std::uint64_t warmups,
                  const std::uint64_t *sustained_drops = nullptr);

enum class workload { paced, saturated, disabled, sustained };
template <class E> constexpr std::optional<E> parse(std::string_view text) {
    template for (constexpr auto e : std::define_static_array(std::meta::enumerators_of(^^E)))
        if (text == std::meta::identifier_of(e))
            return [:e:];
    return std::nullopt;
}
template <class E> constexpr std::string_view name_of(E value) {
    template for (constexpr auto e : std::define_static_array(std::meta::enumerators_of(^^E)))
        if (value == [:e:])
            return std::meta::identifier_of(e);
    return {};
}
// CSV column names are derived from the row so headers and values stay in sync.
struct row {
    std::string_view library, mode;
    unsigned producers;
    std::uint64_t attempts, cold_samples;
    double cold_p50_ns, cold_p99_ns, cold_p999_ns, p50_ns, p99_ns, p999_ns;
    std::uint64_t written, dropped;
    double records_per_sec;
    unsigned migrations;
    double ns_per_tick;
    std::string_view status;
    unsigned offered;
    double feed_seconds, startup_us, idle_cores, wake_p50_ns, wake_p99_ns;
    std::string_view clock;
};
template <class T> void print_csv(const T &record) {
    constexpr auto members = std::define_static_array(
        std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unprivileged()));
    std::string header, values;
    template for (constexpr auto m : members) {
        if (!header.empty()) {
            header += ',';
            values += ',';
        }
        header += std::meta::identifier_of(m);
        values += std::format("{}", record.[:m:]);
    }
    std::println("{}\n{}", header, values);
}
}

module :private;

namespace bench {
const char *library() {
    return "doro";
}
const char *clock_name() {
    using doro::testing::clock_kind;
    switch (doro::testing::clock()) {
    case clock_kind::tsc_mapped:
        return "tsc-mapped";
    case clock_kind::tsc:
        return "tsc";
    default:
        return "qpc";
    }
}
std::uint64_t process_cpu_ns() {
    FILETIME created, exited, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
        return 0;
    auto ticks = [](FILETIME ft) { return (std::uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime; };
    return (ticks(kernel) + ticks(user)) * 100;
}
void *make_timer() {
    return CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
}
void close_timer(void *timer) {
    if (timer)
        CloseHandle(timer);
}
void park_timer(void *timer, std::int64_t ns) {
    LARGE_INTEGER delay;
    delay.QuadPart = -ns / 100;
    if (timer && SetWaitableTimer(timer, &delay, 0, nullptr, nullptr, FALSE))
        WaitForSingleObject(timer, INFINITE);
}
bool start(const char *path, settings options) {
    return bool(doro::start({.ring_bytes = std::size_t(options.ring_kib) * 1024,
                             .console = false,
                             .file = path,
                             .drain_quota = options.drain_quota,
                             .idle_wait = std::chrono::milliseconds(options.idle_ms)}));
}
void settle() {
    // Stays on QPC without an invariant TSC; the 250 ms cap keeps that case bounded.
    const auto begin = std::chrono::steady_clock::now();
    while (doro::testing::clock() == doro::testing::clock_kind::qpc &&
           std::chrono::steady_clock::now() - begin < std::chrono::milliseconds(250))
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
}
void warm(unsigned producer) {
    doro::LOGF!("warm {}", producer);
}
bool flush() {
    return bool(doro::flush());
}
bool stop() {
    return bool(doro::stop());
}
void disabled(unsigned producer, unsigned sequence) {
    doro::DEBUGF!("producer={} sequence={}", producer, sequence);
}
void scalar(unsigned producer, unsigned sequence) {
    doro::LOGF!("producer={} sequence={} value={}", producer, sequence, sequence * 3);
}
void constant(unsigned producer, unsigned sequence) {
    constexpr unsigned budget = 16667;
    doro::LOG!(producer, sequence, budget);
}
void copied(unsigned producer, unsigned sequence, std::string_view text) {
    doro::LOGF!("producer={} sequence={} text={}", producer, sequence, text);
}
void transform(unsigned producer, unsigned sequence, const Transform &position) {
    doro::LOG!(producer, sequence, position);
}
bool counted_event(unsigned producer, unsigned sequence, std::string_view text, const Transform &position) {
    switch (sequence % 3) {
    case 0:
        doro::LOGF!("producer={} sequence={} value={}", producer, sequence, sequence * 3);
        break;
    case 1:
        doro::LOGF!("producer={} sequence={} text={}", producer, sequence, text);
        break;
    default:
        doro::LOG!(producer, sequence, position);
        break;
    }
    return true;
}
std::string_view render_rich(unsigned sequence, float value) {
    static thread_local char buffer[512];
    return doro::testing::render<"frame={0:08x} ms={1:+09.3f}">(buffer, sequence, value);
}
bool counts_match(std::uint64_t written, std::uint64_t lost, std::uint64_t warmups, const std::uint64_t *) {
    auto s = doro::stats();
    return s.written == written + warmups && s.accepted == s.written && s.queue_full == lost && !s.no_slot &&
           !s.oversized && !s.output_errors;
}
}
