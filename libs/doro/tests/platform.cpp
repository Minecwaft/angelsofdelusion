#include <windows.h>
#include <cstdio>
#include <fcntl.h>
#include <io.h>
import doro;

void log_with_windows_headers() {
    doro::error!("Win32 error");
    doro::errorf!("Win32 formatted {}",17);
}

// The test process owns its stderr. Closing the pipe's reader makes the next
// write fail in the CRT without requiring a full disk or a privileged device.
int break_stderr() {
    std::fflush(stderr);
    int descriptors[2];
    int saved = _dup(2);
    if (saved < 0)
        return -1;
    if (_pipe(descriptors, 4096, _O_BINARY) != 0) {
        _close(saved);
        return -1;
    }
    _close(descriptors[0]);
    auto result = _dup2(descriptors[1], 2);
    _close(descriptors[1]);
    if (result < 0) {
        _close(saved);
        return -1;
    }
    return saved;
}
void restore_stderr(int saved) {
    _dup2(saved, 2);
    _close(saved);
    std::clearerr(stderr);
}

std::uintptr_t narrow_test_affinity() {
    DWORD_PTR mask, system;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &mask, &system) || !(mask & (mask - 1)))
        return 0;
    return SetProcessAffinityMask(GetCurrentProcess(), mask & -mask) ? mask : 0;
}
void restore_test_affinity(std::uintptr_t mask) {
    if (mask)
        SetProcessAffinityMask(GetCurrentProcess(), mask);
}
void log_guarded_strings() {
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    auto size = info.dwPageSize;
    auto region =
        static_cast<char *>(VirtualAlloc(nullptr, 2 * size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!region)
        throw std::bad_alloc{};
    DWORD old;
    if (!VirtualProtect(region + size, size, PAGE_NOACCESS, &old)) {
        VirtualFree(region, 0, MEM_RELEASE);
        throw std::runtime_error("guard page");
    }
    std::memset(region, 'g', size);
    for (unsigned i = 0; i <= 257; ++i) {
        auto span = std::string_view(region + size - i, i);
        doro::LOGF!("guard {} {}",i,span);
    }
    VirtualFree(region, 0, MEM_RELEASE);
}
