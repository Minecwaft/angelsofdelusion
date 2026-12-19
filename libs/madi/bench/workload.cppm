module;
#include <windows.h>
export module madi_work;
import std;
import madi.bench;

export namespace work {
inline constexpr unsigned cases = 2000;
inline constexpr unsigned batch = 256;
struct pair { std::uint32_t actual, expected; };
extern pair inputs[cases];
extern std::uint64_t checksum;
extern unsigned completed;
extern long long first, last;
long long ticks() {
    LARGE_INTEGER v;
    QueryPerformanceCounter(&v);
    return v.QuadPart;
}
void prepare(unsigned seed, bool fail, bool burst);
pair sample(unsigned id);
void record(unsigned id, std::uint32_t value);
constexpr std::uint32_t value(unsigned seed, unsigned id) {
    auto x = std::uint32_t(seed + 0x9e3779b9u * (id + 1));
    x ^= x >> 16;
    x *= 0x85ebca6bu;
    return x ^ (x >> 13);
}
constexpr std::uint64_t contribution(unsigned id, std::uint32_t v) {
    return (std::uint64_t(id) + 1) * v;
}
using batch_fn = void (*)(const pair*, std::size_t);
void profile(batch_fn check);
}

module :private;

namespace work {
pair inputs[cases];
std::uint64_t checksum;
unsigned completed;
long long first, last;

void prepare(unsigned seed, bool fail, bool burst) {
    for (unsigned i = 0; i < cases; ++i) {
        auto v = value(seed, i);
        inputs[i] = {v, v ^ unsigned(burst || (fail && i == 137))};
    }

}
pair sample(unsigned id) {
    if (!completed) first = ticks();
    return inputs[id];
}
void record(unsigned id, std::uint32_t v) {
    checksum += contribution(id, v);
    if (++completed == cases) last = ticks();
}
}

namespace {
unsigned plain_failures;
[[gnu::noinline, gnu::cold]] void plain_fail() { ++plain_failures; }
void plain(const work::pair* v, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) if (v[i].actual != v[i].expected) plain_fail();
}
}
void work::profile(batch_fn check) {
    if (std::getenv("MADI_BENCH_FAULT")) { check(inputs, batch); return; }
    DWORD_PTR mask, system;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &mask, &system) || !mask ||
        !SetThreadAffinityMask(GetCurrentThread(), mask & -mask)) std::abort();
    // 15 epochs of at least 1 ms each; madi.bench divides by the batch, giving ns per check.
    auto measure = [&](const char* name, batch_fn fn) {
        auto timed = madi::bench::measure(
            [&] {
                asm volatile("" ::: "memory");
                fn(inputs, batch);
            },
            madi::bench::adaptive{.epochs = 15, .min_time = std::chrono::milliseconds(1)}, batch);
        if (!timed) std::abort();
        std::printf("MICRO %s %.12f\n", name, timed->ns_per_op);
    };
    measure("plain", plain);
    measure("scalar", check);
    if (plain_failures) std::abort();
}
