module;
#include <windows.h>
#include <ioringapi.h>
#include <cpuid.h>
#include <objbase.h>
export module hoshino:platform;
import std;
import std.effects.win32;
import :result;
import :win32;

namespace hoshino::win32::platform {
namespace checked {}
constexpr adapter calls[]{
    {^^::MonitorFromWindow}, {^^::GetMonitorInfoW}, {^^::EnumDisplaySettingsW},
    {^^::CreateIoRing},
    {^^::BuildIoRingWriteFile},
    {^^::SubmitIoRing},
    {^^::CreateJobObjectW, fails::null},
    {^^::DuplicateHandle, fails::zero},
    {^^::CreateProcessW, fails::zero},
    {^^::AssignProcessToJobObject, fails::zero},
    {^^::ResumeThread, fails::invalid_count},
    {^^::SetInformationJobObject, fails::zero},
    {^^::QueryThreadCycleTime, fails::zero},
    {^^::EnableThreadProfiling, fails::status},
    {^^::ReadThreadProfilingData, fails::status},
    {^^::DisableThreadProfiling, fails::status},
    {^^::SetFilePointerEx, fails::zero},
    {^^::SetThreadPriority, fails::zero},
    {^^::CreateFileW, fails::invalid_handle}, {^^::CloseHandle}, {^^::UnmapViewOfFile},
    {^^::ReadFile}, {^^::WriteFile}, {^^::GetFileSizeEx},
    {^^::FlushFileBuffers}, {^^::MoveFileExW}, {^^::DeleteFileW},
    // Counts: zero is the failure, the count is the value.
    {^^::MultiByteToWideChar, fails::null}, {^^::GetModuleFileNameW, fails::null},
    {^^::SetThreadAffinityMask, fails::zero},
    {^^::CreateEventW}, {^^::SetEvent}, {^^::CreateThread}, {^^::SetThreadDescription},
    {^^::CreateFileMappingW}, {^^::MapViewOfFile}, {^^::GetConsoleMode}, {^^::WriteConsoleW},
    {^^::SetThreadSelectedCpuSets}, {^^::CoInitializeEx},
    {^^::GetFinalPathNameByHandleW, fails::null}, {^^::PrefetchVirtualMemory}, {^^::ReadProcessMemory},
};
consteval { inject_checked(^^checked, calls); }
}

export namespace hoshino::win32 {
inline auto nearest_monitor(HWND window) noexcept {
    return platform::checked::MonitorFromWindow(window,MONITOR_DEFAULTTONEAREST);
}
inline auto query_monitor_info(HMONITOR monitor, MONITORINFOEXW *info) noexcept {
    info->cbSize=sizeof(*info);
    return platform::checked::GetMonitorInfoW(monitor,info);
}
inline auto enum_display_settings(const wchar_t *name, DEVMODEW *mode) noexcept {
    mode->dmSize=sizeof(*mode);
    return platform::checked::EnumDisplaySettingsW(name,ENUM_CURRENT_SETTINGS,mode);
}
struct close_handle {
    void operator()(void *h) const noexcept { (void)platform::checked::CloseHandle(h); }
};
using owned_handle = std::unique_ptr<void, close_handle>;
struct unmap_view {
    void operator()(const void *p) const noexcept { (void)platform::checked::UnmapViewOfFile(p); }
};
template <class T> using mapped_view = std::unique_ptr<T, unmap_view>;

inline std::error_code last_error(unsigned code = GetLastError()) noexcept {
    return {int(code ? code : ERROR_GEN_FAILURE), std::system_category()};
}
inline result<std::filesystem::path> executable_path() {
    std::wstring value(512, L'\0');
    for (;;) {
        auto n = platform::checked::GetModuleFileNameW(nullptr, value.data(), DWORD(value.size()))??;
        if (n < value.size()) {
            value.resize(n);
            return std::filesystem::path(std::move(value));
        }
        value.resize(value.size() * 2);
    }
}
// The span form writes exactly the converted characters, with no terminator.
inline result<std::size_t> widen_utf8(std::string_view text, std::span<wchar_t> out) noexcept {
    if (text.empty()) return 0;
    if (out.empty() || text.size() > INT_MAX || out.size() > INT_MAX)
        return std::unexpected(std::make_error_code(std::errc::invalid_argument));
    return platform::checked::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(text.size()),
                                                  out.data(), int(out.size()))??;
}
inline result<std::wstring> widen_utf8(std::string_view text) {
    std::wstring out(text.size(), L'\0');
    out.resize(widen_utf8(text, out)??);
    return out;
}
inline result<void> write_all(void *file, std::span<const std::byte> bytes) noexcept {
    while (!bytes.empty()) {
        DWORD n{};
        const auto size = DWORD(std::min<std::size_t>(bytes.size(), 1u << 20));
        platform::checked::WriteFile(file, bytes.data(), size, &n, nullptr)??;
        if (!n) return std::unexpected(std::make_error_code(std::errc::io_error));
        bytes = bytes.subspan(n);
    }
    return {};
}
inline result<void> write_all(void *file, std::span<const char> bytes) noexcept {
    return write_all(file, std::as_bytes(bytes));
}

// CREATE_NEW gives this call exclusive ownership of the staging file. Preserve
// the producer's error domain and close the file before renaming or deleting it.
template<class Produce, class Map>
auto publish_stream(const std::filesystem::path &path, bool replace, std::wstring_view suffix,
                    Produce produce, Map map) -> result<void, std::invoke_result_t<Map, std::error_code>> {
    const auto &name = path.native();
    constexpr std::size_t limit = 32768;
    if (name.empty() || name.contains(wchar_t{}) || suffix.empty() || suffix.contains(wchar_t{}) ||
        suffix.size() >= limit || name.size() >= limit - suffix.size())
        return std::unexpected(map(std::make_error_code(std::errc::invalid_argument)));
    std::wstring tmp;
    tmp.reserve(name.size() + suffix.size());
    tmp.append(name).append(suffix);
    auto raw = platform::checked::CreateFileW(tmp.data(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                              FILE_ATTRIBUTE_NORMAL, nullptr) ?? map;
    bool published = false;
    defer { if (!published) (void)platform::checked::DeleteFileW(tmp.data()); };
    owned_handle file{raw};
    produce(file.get())??;
    platform::checked::FlushFileBuffers(file.get()) ?? map;
    platform::checked::CloseHandle(file.release()) ?? map;
    platform::checked::MoveFileExW(tmp.data(), path.c_str(), MOVEFILE_WRITE_THROUGH |
                                  (replace ? MOVEFILE_REPLACE_EXISTING : 0)) ?? map;
    published = true;
    return {};
}
inline result<void> publish_file(const std::filesystem::path &path, std::span<const std::byte> bytes,
                                 bool replace = true) noexcept {
    return publish_stream(path, replace, L".pending", [&](void *h) { return write_all(h, bytes); },
                          [](std::error_code e) { return e; });
}
inline result<std::size_t> read_file(const std::filesystem::path& path,std::span<std::byte> bytes) noexcept {
    if(path.native().find(wchar_t{})!=std::wstring::npos)
        return std::unexpected(std::make_error_code(std::errc::invalid_argument));
    owned_handle file{platform::checked::CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_DELETE,nullptr,
                                   OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr)??};
    auto read=[&]() noexcept -> result<std::size_t> {
        LARGE_INTEGER size{};
        platform::checked::GetFileSizeEx(file.get(),&size)??;
        if(size.QuadPart<0 || std::uint64_t(size.QuadPart)>bytes.size())
            return std::unexpected(std::make_error_code(std::errc::no_buffer_space));
        auto remaining=bytes.first(size.QuadPart);
        while(!remaining.empty()) {
            DWORD n{};
            platform::checked::ReadFile(file.get(),remaining.data(),static_cast<DWORD>(std::min<std::size_t>(remaining.size(),1u<<20)),&n,nullptr)??;
            if(!n) return std::unexpected(std::make_error_code(std::errc::io_error));
            remaining=remaining.subspan(n);
        }
        return std::size_t(size.QuadPart);
    };
    auto data=read();
    platform::checked::CloseHandle(file.release())??;
    return data;
}

inline void wait_on_address(const volatile void *word, const void *prior, std::size_t bytes,
                            std::uint32_t timeout = INFINITE) noexcept {
    (void)WaitOnAddress(const_cast<volatile void *>(word), const_cast<void *>(prior), bytes, timeout);
}
inline void wake_one(void *word) noexcept { WakeByAddressSingle(word); }
inline void wake_all(void *word) noexcept { WakeByAddressAll(word); }
inline result<void> pin_thread(std::uint32_t cpu) noexcept {
    if (cpu >= 64) return std::unexpected(last_error(ERROR_INVALID_PARAMETER));
    return platform::checked::SetThreadAffinityMask(GetCurrentThread(), DWORD_PTR{1} << cpu);
}

inline constexpr std::uint32_t infinite = INFINITE;
// The index wait_any returns when the timeout elapses (or the wait fails).
inline constexpr std::uint32_t wait_timeout = 0xFFFFFFFFu;
// An auto-reset event unless `manual`; unsignaled unless `initial`.
inline result<owned_handle> make_event(bool manual = false, bool initial = false) noexcept {
    return owned_handle{platform::checked::CreateEventW(nullptr, manual, initial, nullptr)??};
}
inline void signal(void *event) noexcept { (void)platform::checked::SetEvent(event); }
inline void reset(void *event) noexcept { (void)ResetEvent(event); }
// Whether `object` was signaled within `ms` milliseconds.
inline bool wait(void *object, std::uint32_t ms = INFINITE) noexcept {
    return WaitForSingleObject(object, ms) == WAIT_OBJECT_0;
}
// The index of a signaled object, or wait_timeout.
inline std::uint32_t wait_any(std::span<void *const> objects, std::uint32_t ms = INFINITE) noexcept {
    const DWORD r = WaitForMultipleObjects(DWORD(objects.size()), objects.data(), FALSE, ms);
    return r >= WAIT_OBJECT_0 && r < WAIT_OBJECT_0 + objects.size() ? r - WAIT_OBJECT_0 : wait_timeout;
}

using thread_entry = unsigned long(WINAPI *)(void *);
// Names the thread for debuggers and profilers; a failure leaves it unnamed.
inline void set_description(void *thread, const wchar_t *description) noexcept {
    if (description) (void)platform::checked::SetThreadDescription(thread, description);
}
inline result<owned_handle> start_thread(thread_entry entry, void *argument,
                                         const wchar_t *description = nullptr) noexcept {
    owned_handle thread{platform::checked::CreateThread(nullptr, 0, entry, argument, 0, nullptr)??};
    set_description(thread.get(), description);
    return thread;
}
inline void join(void *thread) noexcept { (void)WaitForSingleObject(thread, INFINITE); }
inline std::uint32_t thread_id() noexcept { return GetCurrentThreadId(); }
inline std::uint32_t process_id() noexcept { return GetCurrentProcessId(); }
inline std::uint32_t current_processor() noexcept { return GetCurrentProcessorNumber(); }

// An SRW lock: no initialization call, never allocates.
class srw_lock {
    SRWLOCK lock_ = SRWLOCK_INIT;
public:
    void acquire() noexcept { AcquireSRWLockExclusive(&lock_); }
    void release() noexcept { ReleaseSRWLockExclusive(&lock_); }
    void acquire_shared() noexcept { AcquireSRWLockShared(&lock_); }
    void release_shared() noexcept { ReleaseSRWLockShared(&lock_); }
};
struct scoped_lock {
    srw_lock &lock;
    explicit scoped_lock(srw_lock &l) noexcept : lock(l) { lock.acquire(); }
    scoped_lock(const scoped_lock &) = delete;
    ~scoped_lock() { lock.release(); }
};

struct cpu_record {
    std::uint32_t id;
    std::uint8_t core, llc, logical, parked;
};
inline std::uint32_t cpu_topology(std::span<cpu_record> out) noexcept {
    alignas(8) std::array<std::byte, 256 * sizeof(SYSTEM_CPU_SET_INFORMATION)> buffer;
    ULONG length = 0;
    if (!GetSystemCpuSetInformation(reinterpret_cast<SYSTEM_CPU_SET_INFORMATION *>(buffer.data()),
                                    ULONG(buffer.size()), &length, GetCurrentProcess(), 0))
        return 0;
    std::uint32_t n = 0;
    for (ULONG at = 0; at < length && n < out.size();) {
        const auto *info = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION *>(buffer.data() + at);
        if (!info->Size) break;
        if (info->Type == CpuSetInformation && info->CpuSet.Group == 0)
            out[n++] = {std::uint32_t(info->CpuSet.Id), info->CpuSet.CoreIndex, info->CpuSet.LastLevelCacheIndex,
                        info->CpuSet.LogicalProcessorIndex, std::uint8_t(info->CpuSet.Parked)};
        at += info->Size;
    }
    return n;
}
// Soft affinity: the scheduler prefers these sets for the calling thread (it may still move it).
inline result<void> select_cpu_sets(std::span<const std::uint32_t> ids) noexcept {
    static_assert(sizeof(ULONG) == sizeof(std::uint32_t));
    return platform::checked::SetThreadSelectedCpuSets(GetCurrentThread(), reinterpret_cast<const ULONG *>(ids.data()),
                                                       ULONG(ids.size()));
}
inline bool single_processor_group() noexcept { return GetActiveProcessorGroupCount() == 1; }
// Logical processors in the calling process's group.
inline std::uint32_t logical_processors() noexcept {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    return info.dwNumberOfProcessors;
}
inline std::uintptr_t process_affinity() noexcept {
    DWORD_PTR process{}, system{};
    return GetProcessAffinityMask(GetCurrentProcess(), &process, &system) ? process : 0;
}
// The previous mask, or 0 when the call failed.
inline std::uintptr_t set_thread_affinity(std::uintptr_t mask) noexcept {
    return SetThreadAffinityMask(GetCurrentThread(), mask);
}
// The CPUID brand string, trimmed (48 characters at most), viewing `out`.
inline std::string_view processor_brand(std::array<char, 49> &out) noexcept {
    out.fill(0);
    unsigned regs[12]{};
    for (unsigned leaf = 0; leaf < 3; ++leaf)
        if (!__get_cpuid(0x80000002 + leaf, &regs[leaf * 4], &regs[leaf * 4 + 1], &regs[leaf * 4 + 2],
                         &regs[leaf * 4 + 3]))
            return {};
    std::memcpy(out.data(), regs, 48);
    std::string_view s(out.data());
    while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
    while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
    return s;
}

inline bool not_found(std::error_code e) noexcept {
    return e.category() == std::system_category() && (e.value() == ERROR_FILE_NOT_FOUND || e.value() == ERROR_PATH_NOT_FOUND);
}
inline bool already_exists(std::error_code e) noexcept {
    return e.category() == std::system_category() && (e.value() == ERROR_ALREADY_EXISTS || e.value() == ERROR_FILE_EXISTS);
}
inline result<owned_handle> open_read(const std::filesystem::path &path) noexcept {
    if (path.empty() || path.native().contains(wchar_t{}))
        return std::unexpected(last_error(ERROR_BAD_PATHNAME));
    return owned_handle{platform::checked::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)??};
}
// A directory handle for name queries only (no access rights).
inline result<owned_handle> open_directory(const std::filesystem::path &path) noexcept {
    return owned_handle{platform::checked::CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                                       OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr)??};
}
inline result<std::uint64_t> file_size(void *file) noexcept {
    LARGE_INTEGER size{};
    platform::checked::GetFileSizeEx(file, &size)??;
    return std::uint64_t(size.QuadPart);
}
// One synchronous read at an explicit offset (at most 1 MiB); zero bytes is end of file.
inline result<std::size_t> read_at(void *file, std::uint64_t offset, std::span<std::byte> out) noexcept {
    OVERLAPPED at{};
    at.Offset = DWORD(offset);
    at.OffsetHigh = DWORD(offset >> 32);
    DWORD n{};
    platform::checked::ReadFile(file, out.data(), DWORD(std::min<std::size_t>(out.size(), 1u << 20)), &n, &at)??;
    return std::size_t(n);
}
// The resolved name (junctions followed, extended `\\?\` prefix) of an open file or directory.
inline result<std::filesystem::path> final_path(void *file) {
    std::wstring name(32768, L'\0');
    auto n = platform::checked::GetFinalPathNameByHandleW(file, name.data(), DWORD(name.size()), 0)??;
    if (n >= name.size()) return std::unexpected(last_error(ERROR_INSUFFICIENT_BUFFER));
    name.resize(n);
    return std::filesystem::path(std::move(name));
}
// A read-only section and view over an open file. The view keeps the section alive.
inline result<mapped_view<std::byte>> map_whole(void *file) noexcept {
    owned_handle section{platform::checked::CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr)??};
    return mapped_view<std::byte>{static_cast<std::byte *>(platform::checked::MapViewOfFile(section.get(), FILE_MAP_READ, 0, 0, 0)??)};
}
inline std::size_t page_size() noexcept {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    return info.dwPageSize;
}
// Layout-compatible with WIN32_MEMORY_RANGE_ENTRY.
struct memory_range {
    void *base;
    std::size_t bytes;
};
static_assert(sizeof(memory_range) == sizeof(WIN32_MEMORY_RANGE_ENTRY));
// Asks the memory manager to page in mapped ranges ahead of use.
inline bool prefetch(std::span<memory_range> ranges) noexcept {
    return ranges.empty() || bool(platform::checked::PrefetchVirtualMemory(
        GetCurrentProcess(), ranges.size(), reinterpret_cast<WIN32_MEMORY_RANGE_ENTRY *>(ranges.data()), 0));
}
// Copies from this process's own memory, failing instead of faulting when a mapped page is
// inaccessible (a truncated or removed file). Returns the bytes copied.
inline result<std::size_t> guarded_copy(const void *from, std::span<std::byte> out) noexcept {
    SIZE_T n{};
    platform::checked::ReadProcessMemory(GetCurrentProcess(), from, out.data(), out.size(), &n)??;
    return std::size_t(n);
}

// A read-only view of a whole file: zero-copy input. The view keeps its section alive after both
// handles close.
struct mapped_file {
    mapped_view<const std::byte> data;
    std::size_t size{};
    std::span<const std::byte> bytes() const noexcept { return {data.get(), size}; }
};
inline result<mapped_file> map_read(const std::filesystem::path &path) noexcept {
    if (path.empty() || path.native().contains(wchar_t{}))
        return std::unexpected(last_error(ERROR_BAD_PATHNAME));
    owned_handle file{platform::checked::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)??};
    LARGE_INTEGER size{};
    platform::checked::GetFileSizeEx(file.get(), &size)??;
    if (size.QuadPart <= 0) return std::unexpected(last_error(ERROR_HANDLE_EOF));
    owned_handle section{platform::checked::CreateFileMappingW(file.get(), nullptr, PAGE_READONLY, 0, 0, nullptr)??};
    auto view = platform::checked::MapViewOfFile(section.get(), FILE_MAP_READ, 0, 0, 0)??;
    return mapped_file{mapped_view<const std::byte>{static_cast<const std::byte *>(view)}, std::size_t(size.QuadPart)};
}
template <class T> requires std::is_trivially_destructible_v<T>
struct shared_memory {
    owned_handle section;
    mapped_view<T> view;
    T *operator->() const noexcept { return view.get(); }
    T &operator*() const noexcept { return *view; }
    static result<shared_memory> create(bool inheritable = false) noexcept {
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, inheritable};
        owned_handle section{platform::checked::CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0,
                                                                  DWORD(sizeof(T)), nullptr)??};
        auto view = platform::checked::MapViewOfFile(section.get(), FILE_MAP_ALL_ACCESS, 0, 0, sizeof(T))??;
        return shared_memory{std::move(section), mapped_view<T>{static_cast<T *>(view)}};
    }
    static result<mapped_view<T>> open(std::uint64_t handle) noexcept {
        auto view = platform::checked::MapViewOfFile(reinterpret_cast<HANDLE>(handle), FILE_MAP_ALL_ACCESS, 0, 0,
                                                     sizeof(T))??;
        return mapped_view<T>{static_cast<T *>(view)};
    }
    std::uint64_t handle_value() const noexcept { return std::uint64_t(reinterpret_cast<std::uintptr_t>(section.get())); }
};
// Two adjacent views of the same pagefile-backed section pages. A record that crosses the end of
// the first view continues linearly into the second, so producers never split a store.
struct mirror {
    std::byte *base;
    mapped_view<std::byte> first, second;
};
class mirror_mapper {
    owned_handle section_;
    std::size_t capacity_ = 0;
public:
    // `count` rings of `ring_bytes` each; ring_bytes must be a multiple of the allocation granularity.
    bool open(std::size_t ring_bytes, std::size_t count) noexcept {
        SYSTEM_INFO info{};
        GetSystemInfo(&info);
        if (!count || ring_bytes % info.dwAllocationGranularity ||
            ring_bytes > std::numeric_limits<std::size_t>::max() / 2 / count)
            return false;
        const auto total = ring_bytes * count;
        auto s = platform::checked::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                                       DWORD(total >> 32), DWORD(total), nullptr);
        if (!s) return false;
        section_.reset(*s);
        capacity_ = ring_bytes;
        return true;
    }
    std::optional<mirror> map(std::size_t index) noexcept {
        auto base = static_cast<std::byte *>(VirtualAlloc2(nullptr, nullptr, 2 * capacity_,
                                                           MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0));
        if (!base) return std::nullopt;
        if (!VirtualFree(base, capacity_, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
            VirtualFree(base, 0, MEM_RELEASE);
            return std::nullopt;
        }
        auto view = [&](std::byte *at) {
            return static_cast<std::byte *>(MapViewOfFile3(section_.get(), GetCurrentProcess(), at, index * capacity_,
                                                           capacity_, MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, nullptr, 0));
        };
        mirror m{base, mapped_view<std::byte>{view(base)}, nullptr};
        auto second = base + capacity_;
        if (!m.first) {
            VirtualFree(base, 0, MEM_RELEASE);
            VirtualFree(second, 0, MEM_RELEASE);
            return std::nullopt;
        }
        m.second.reset(view(second));
        if (!m.second) {
            VirtualFree(second, 0, MEM_RELEASE);
            return std::nullopt;
        }
        return m;
    }
};

template <class T> class com_ptr {
    T *p_{};
public:
    com_ptr() = default;
    explicit com_ptr(T *p) noexcept : p_(p) {}
    com_ptr(const com_ptr &) = delete;
    com_ptr &operator=(const com_ptr &) = delete;
    com_ptr(com_ptr &&o) noexcept : p_(std::exchange(o.p_, nullptr)) {}
    com_ptr &operator=(com_ptr &&o) noexcept {
        if (this != &o) { reset(); p_ = std::exchange(o.p_, nullptr); }
        return *this;
    }
    ~com_ptr() { reset(); }
    void reset() noexcept { if (p_) std::exchange(p_, nullptr)->Release(); }
    T *get() const noexcept { return p_; }
    T *operator->() const noexcept { return p_; }
    explicit operator bool() const noexcept { return p_ != nullptr; }
    // For out-parameters: releases the current reference first.
    T **put() noexcept { reset(); return &p_; }
    void **put_void() noexcept { reset(); return reinterpret_cast<void **>(&p_); }
};
constexpr bool com_usable(long hr, bool any_apartment) noexcept {
    return hr >= 0 || (any_apartment && hr == long(0x80010106u));
}
class com_apartment {
    long hr_;
public:
    com_apartment() noexcept : hr_(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
    com_apartment(const com_apartment &) = delete;
    ~com_apartment() { if (hr_ >= 0) CoUninitialize(); }
    long status() const noexcept { return hr_; }
    bool usable(bool any_apartment = false) const noexcept {
        return com_usable(hr_, any_apartment);
    }
};

enum class stream : unsigned char { output, error };
// The process standard handle; null when absent (a detached process).
inline void *standard(stream s) noexcept {
    auto h = GetStdHandle(s == stream::output ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
    return h == INVALID_HANDLE_VALUE ? nullptr : h;
}
inline bool is_console(void *h) noexcept {
    DWORD mode;
    return h && platform::checked::GetConsoleMode(h, &mode).has_value();
}
inline result<void> write_console(void *console, std::span<const wchar_t> text) noexcept {
    while (!text.empty()) {
        DWORD written = 0;
        platform::checked::WriteConsoleW(console, text.data(), DWORD(text.size()), &written, nullptr)??;
        if (!written) return std::unexpected(last_error(ERROR_WRITE_FAULT));
        text = text.subspan(written);
    }
    return {};
}
inline result<void> write(void *h, std::string_view text) noexcept {
    if (!h || text.empty()) return {};
    if (!is_console(h)) return write_all(h, text);
    std::array<wchar_t, 2048> wide;
    while (!text.empty()) {
        // Never split a UTF-8 sequence: back up to a lead byte.
        auto n = std::min(text.size(), wide.size());
        while (n < text.size() && n && (static_cast<unsigned char>(text[n]) & 0xC0) == 0x80) --n;
        if (!n) n = std::min(text.size(), wide.size());
        auto count = widen_utf8(text.substr(0, n), wide);
        if (!count) return write_all(h, text);
        write_console(h, std::span(wide).first(*count))??;
        text.remove_prefix(n);
    }
    return {};
}
inline result<void> write(stream s, std::string_view text) noexcept { return write(standard(s), text); }
}

export namespace hoshino {
struct surface_handles {
    std::uintptr_t instance{}, window{};
};
}

export namespace hoshino::win32 {
using handle = void *;
inline result<void> write_file(const std::wstring &path, std::string_view bytes) noexcept {
    hoshino::win32::owned_handle file{platform::checked::CreateFileW(
        path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)??};
    return hoshino::win32::write_all(file.get(), bytes);
}

// A job that kills its processes when the parent closes it or exits, and turns an unhandled
// exception into process termination with the exception code instead of an error dialog.
inline result<owned_handle> create_job() noexcept {
    hoshino::win32::owned_handle job{platform::checked::CreateJobObjectW(nullptr, nullptr)??};
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags =
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
    platform::checked::SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof limits)??;
    return job;
}

inline std::wstring self_path() {
    return hoshino::win32::executable_path().value_or(std::filesystem::path{}).native();
}

// Starts `command` suspended, places it in `job`, then resumes it.
inline result<owned_handle> spawn(const std::wstring &exe, std::wstring command, handle job) noexcept {
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    HANDLE std_handles[3] = {GetStdHandle(STD_INPUT_HANDLE), GetStdHandle(STD_OUTPUT_HANDLE),
                             GetStdHandle(STD_ERROR_HANDLE)};
    owned_handle inherited[3];
    for (int i = 0; i < 3; ++i) {
        if (!std_handles[i] || std_handles[i] == INVALID_HANDLE_VALUE)
            continue;
        HANDLE copy{};
        platform::checked::DuplicateHandle(GetCurrentProcess(), std_handles[i], GetCurrentProcess(), &copy, 0, TRUE,
                                 DUPLICATE_SAME_ACCESS)??;
        inherited[i].reset(copy);
    }
    si.hStdInput = inherited[0].get();
    si.hStdOutput = inherited[1].get();
    si.hStdError = inherited[2].get();
    PROCESS_INFORMATION pi{};
    platform::checked::CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED, nullptr,
                            nullptr, &si, &pi)??;
    owned_handle process{pi.hProcess}, thread{pi.hThread};
    // A suspended child outside the job survives closing its process handle.
    errdefer { (void)TerminateProcess(process.get(), 2); };
    platform::checked::AssignProcessToJobObject(job, process.get())??;
    (void)platform::checked::ResumeThread(thread.get())??;
    return process;
}

inline std::uint32_t exit_code(handle process) noexcept {
    DWORD code = 0;
    GetExitCodeProcess(process, &code);
    return code;
}
inline void terminate(handle job, std::uint32_t code) noexcept { TerminateJobObject(job, code); }
// Runs `flush` when an exception reaches the top of a thread unhandled (a native fault), then
// lets Windows continue as before: the process still ends with the original fault status,
// and an attached debugger still stops first. It uses no allocation.
inline constinit void (*crash_flush)() noexcept = nullptr;
inline LONG WINAPI crash_filter(EXCEPTION_POINTERS *) {
    if (auto f = crash_flush)
        f();
    return EXCEPTION_CONTINUE_SEARCH;
}
inline void on_crash(void (*flush)() noexcept) noexcept {
    crash_flush = flush;
    SetUnhandledExceptionFilter(crash_filter);
}
// No error dialogs in a child process: a fault ends the process and the parent reports it.
inline void quiet_faults() noexcept { SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX); }
// The status a timed-out child is terminated with (STATUS_TIMEOUT).
inline constexpr std::uint32_t timeout_status = 0x00000102u;
inline result<std::uint64_t> thread_cycles() noexcept {
    ULONG64 cycles = 0;
    platform::checked::QueryThreadCycleTime(GetCurrentThread(), &cycles)??;
    return cycles;
}
// Dispatch profiling records the calling thread's context-switch count.
inline result<handle> start_dispatch_profiling() noexcept {
    HANDLE h = nullptr;
    platform::checked::EnableThreadProfiling(GetCurrentThread(), THREAD_PROFILING_FLAG_DISPATCH, 0, &h)??;
    return h;
}
inline result<std::uint64_t> context_switches(handle h) noexcept {
    PERFORMANCE_DATA d{};
    d.Size = sizeof d;
    d.Version = PERFORMANCE_DATA_VERSION;
    platform::checked::ReadThreadProfilingData(h, READ_THREAD_PROFILING_FLAG_DISPATCHING, &d)??;
    return d.ContextSwitchCount;
}
inline void stop_dispatch_profiling(handle h) noexcept { (void)platform::checked::DisableThreadProfiling(h); }

inline result<void> widen(std::string_view text, std::span<wchar_t> out) noexcept {
    if (text.empty() || text.contains(char{}) || out.size() < 2)
        return std::unexpected(last_error(ERROR_BAD_PATHNAME));
    auto n = hoshino::win32::widen_utf8(text, out.first(out.size() - 1))??;
    out[n] = 0;
    return {};
}
inline result<hoshino::win32::owned_handle> create_output(std::string_view path) noexcept {
    std::array<wchar_t, 1024> wide;
    widen(path, wide)??;
    return hoshino::win32::owned_handle{platform::checked::CreateFileW(
        wide.data(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)??};
}
inline result<void> rewind(handle h) noexcept {
    LARGE_INTEGER zero{};
    return platform::checked::SetFilePointerEx(h, zero, nullptr, FILE_BEGIN);
}
inline result<void> pin_current_thread(std::uint32_t cpu) noexcept {
    hoshino::win32::pin_thread(cpu)??;
    return platform::checked::SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
}
// Runs `body(context)` on a new thread and waits for it. Returns the thread's ID.
inline result<std::uint32_t> run_on_thread(unsigned long (*body)(void *), void *context) noexcept {
    auto thread = hoshino::win32::start_thread(body, context)??;
    const auto id = GetThreadId(thread.get());
    hoshino::win32::join(thread.get());
    return id;
}
inline constexpr unsigned long thread_attach = DLL_THREAD_ATTACH, thread_detach = DLL_THREAD_DETACH;
using tls_callback = void(NTAPI *)(void *, unsigned long, void *);

inline handle standard_error() noexcept { return hoshino::win32::standard(hoshino::win32::stream::error); }

inline std::uint64_t tick_count() noexcept { return GetTickCount64(); }
// A TLS index whose slot lives in the TEB itself (TlsSlots, gs:0x1480), or nothing when all 64
// inline slots are taken. Indexes past 63 use the separately allocated expansion slots.
inline std::optional<std::uint32_t> inline_tls_index() noexcept {
    static_assert(TLS_MINIMUM_AVAILABLE == 64);
    std::uint32_t taken[TLS_MINIMUM_AVAILABLE];
    std::size_t count = 0;
    std::optional<std::uint32_t> found;
    for (;;) {
        auto index = TlsAlloc();
        if (index == TLS_OUT_OF_INDEXES)
            break;
        if (index < TLS_MINIMUM_AVAILABLE) {
            found = index;
            break;
        }
        if (count == std::size(taken)) {
            TlsFree(index);
            break;
        }
        taken[count++] = index;
    }
    while (count)
        TlsFree(taken[--count]);
    return found;
}
inline std::uintptr_t tls_value(std::uint32_t index) noexcept {
    return reinterpret_cast<std::uintptr_t>(TlsGetValue(index));
}
inline void set_tls_value(std::uint32_t index, std::uintptr_t value) noexcept {
    TlsSetValue(index, reinterpret_cast<void *>(value));
}
inline void pause() noexcept { YieldProcessor(); }
inline void yield() noexcept { SwitchToThread(); }
inline void flush_process_write_buffers() noexcept { FlushProcessWriteBuffers(); }
inline void prefault(std::byte *at, std::size_t bytes) noexcept {
    for (std::size_t offset = 0; offset < bytes; offset += 4096)
        __atomic_store_n(at + offset, std::byte{}, __ATOMIC_RELAXED);
}

inline result<owned_handle> open_append(const wchar_t *path) noexcept {
    return platform::checked::CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr)
        .transform([](handle h) { return owned_handle{h}; });
}
inline result<owned_handle> open_overlapped(const wchar_t *path) noexcept {
    return platform::checked::CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr)
        .transform([](handle h) { return owned_handle{h}; });
}
class io_ring {
    HIORING ring = nullptr;

  public:
    io_ring() = default;
    io_ring(const io_ring &) = delete;
    ~io_ring() {
        if (ring)
            CloseIoRing(ring);
    }
    result<void> open(std::uint32_t depth) noexcept {
        IORING_CAPABILITIES caps;
        if (FAILED(QueryIoRingCapabilities(&caps)) || caps.MaxVersion < IORING_VERSION_3)
            return std::unexpected(std::make_error_code(std::errc::function_not_supported));
        IORING_CREATE_FLAGS flags{IORING_CREATE_REQUIRED_FLAGS_NONE, IORING_CREATE_ADVISORY_FLAGS_NONE};
        return platform::checked::CreateIoRing(IORING_VERSION_3, flags, depth, depth * 2, &ring);
    }
    result<void> write(handle file, std::span<const char> bytes, std::uint64_t offset,
                                               std::uintptr_t tag) noexcept {
        auto r = platform::checked::BuildIoRingWriteFile(ring, IoRingHandleRefFromHandle(file),
                                               IoRingBufferRefFromPointer(const_cast<char *>(bytes.data())),
                                               static_cast<UINT32>(bytes.size()), offset, FILE_WRITE_FLAGS_NONE, tag,
                                               IOSQE_FLAGS_NONE);
        if (!r)
            return r;
        return platform::checked::SubmitIoRing(ring, 0, 0, nullptr);
    }
    // Optionally waits for at least one completion, then reports each finished tag with its
    // result: finished(tag, error_code). Fails only when the wait itself fails; a failed write is
    // still a completion, and the caller decides what it means.
    template <class F> result<void> reap(bool wait, F &&finished) noexcept {
        if (wait)
            platform::checked::SubmitIoRing(ring, 1, INFINITE, nullptr)??;
        IORING_CQE cqe;
        while (PopIoRingCompletion(ring, &cqe) == S_OK) {
            std::error_code code;
            if (FAILED(cqe.ResultCode)) {
                const auto hr = static_cast<long>(cqe.ResultCode);
                code = std::error_code(static_cast<int>((hr & 0x1FFF0000) == 0x00070000 ? hr & 0xFFFF : hr),
                                       std::system_category());
            }
            finished(cqe.UserData, code);
        }
        return {};
    }
};
}
