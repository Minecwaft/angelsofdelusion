module;
#include <windows.h>
#include <cstdio>
export module madi_bench_self.system;
import std;

export namespace bench::system {
inline std::FILE* errors() { return stderr; }
// The same allowed logical processor in every process, away from CPU 0 and 1 when possible.
inline bool pin() noexcept {
    DWORD_PTR process = 0, all = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &process, &all) || !process)
        return false;
    const auto candidates = process & ~DWORD_PTR{3};
    const auto allowed = candidates ? candidates : process;
    return SetThreadAffinityMask(GetCurrentThread(), allowed & -allowed) != 0;
}
inline unsigned current_cpu() noexcept { return GetCurrentProcessorNumber(); }
}
