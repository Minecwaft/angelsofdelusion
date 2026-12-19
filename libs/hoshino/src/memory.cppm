module;
#include <windows.h>
#include <immintrin.h>
#include <memoryapi.h>
#include <psapi.h>
export module hoshino:memory;
import std;
import std.effects.win32;
import :result;
import :win32;
import :platform;
import :delta;

namespace hoshino::memory::native {
using hoshino::result;

// Each call that reports failure through its return value is listed with its convention;
// hoshino generates a hoshino::result-returning wrapper of the same name in `checked`.
using hoshino::win32::fails;
constexpr hoshino::win32::adapter adapters[]{
    {^^::VirtualAlloc2, fails::null},
    {^^::VirtualAlloc, fails::null},
    {^^::VirtualFree, fails::zero},
    {^^::PrefetchVirtualMemory, fails::zero},
    {^^::K32GetProcessMemoryInfo, fails::zero},
    {^^::OpenProcessToken, fails::zero},
    {^^::LookupPrivilegeValueW, fails::zero},
};
namespace checked {}
consteval { hoshino::win32::inject_checked(^^checked, adapters); }

[[=std::meta::effects::trusted, =std::meta::effects::performs{}]]
inline result<std::byte *> reserve(std::size_t bytes, std::size_t alignment) noexcept {
    MEM_ADDRESS_REQUIREMENTS req{};
    req.Alignment = alignment;
    MEM_EXTENDED_PARAMETER param{};
    param.Type = MemExtendedParameterAddressRequirements;
    param.Pointer = &req;
    return checked::VirtualAlloc2(nullptr, nullptr, bytes, MEM_RESERVE, PAGE_READWRITE, &param, 1)
        .transform([](void *p) { return static_cast<std::byte *>(p); });
}
[[=std::meta::effects::trusted, =std::meta::effects::performs{}]]
inline result<void> commit(std::byte *p, std::size_t bytes) noexcept {
    return checked::VirtualAlloc(p, bytes, MEM_COMMIT, PAGE_READWRITE).transform([](void *) {});
}
// Decommit and release fail only for addresses that are not a reservation's, which the owner never
// passes; the result is dropped after the call.
inline void decommit(std::byte *p, std::size_t bytes) noexcept { (void)checked::VirtualFree(p, bytes, MEM_DECOMMIT); }
[[=std::meta::effects::trusted, =std::meta::effects::performs{}]]
inline void release(std::byte *p) noexcept { (void)checked::VirtualFree(p, 0, MEM_RELEASE); }

inline result<void> enable_lock_memory() noexcept {
    HANDLE raw{};
    checked::OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &raw)??;
    win32::owned_handle token{raw};
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    checked::LookupPrivilegeValueW(nullptr, L"SeLockMemoryPrivilege", &tp.Privileges[0].Luid)??;
    SetLastError(ERROR_SUCCESS);
    const BOOL ok = AdjustTokenPrivileges(token.get(), FALSE, &tp, 0, nullptr, nullptr);
    if (const DWORD code = GetLastError(); !ok || code != ERROR_SUCCESS)
        return std::unexpected(win32::last_error(code ? code : ERROR_GEN_FAILURE));
    return {};
}
inline std::size_t large_page_minimum() noexcept { return GetLargePageMinimum(); }

// Placeholders: reserved address space that is later split and replaced piece by piece.
[[=std::meta::effects::trusted, =std::meta::effects::performs{}]]
inline result<std::byte *> reserve_placeholder(std::size_t bytes, std::size_t alignment) noexcept {
    MEM_ADDRESS_REQUIREMENTS req{};
    req.Alignment = alignment;
    MEM_EXTENDED_PARAMETER param{};
    param.Type = MemExtendedParameterAddressRequirements;
    param.Pointer = &req;
    return checked::VirtualAlloc2(nullptr, nullptr, bytes, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, &param, 1)
        .transform([](void *p) { return static_cast<std::byte *>(p); });
}
// Splits [p, p + bytes) off the front of the placeholder that starts at p.
[[=std::meta::effects::trusted, =std::meta::effects::performs{}]]
inline result<void> split_placeholder(std::byte *p, std::size_t bytes) noexcept {
    return checked::VirtualFree(p, bytes, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
}
// Replaces the placeholder [p, p + bytes) with committed large pages.
[[=std::meta::effects::trusted, =std::meta::effects::performs{}]]
inline result<void> replace_large(std::byte *p, std::size_t bytes) noexcept {
    return checked::VirtualAlloc2(nullptr, p, bytes, MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES | MEM_REPLACE_PLACEHOLDER,
                                  PAGE_READWRITE, nullptr, 0)
        .transform([](void *) {});
}
// Replaces the placeholder [p, p + bytes) with committed 4 KiB pages (the fallback).
[[=std::meta::effects::trusted, =std::meta::effects::performs{}]]
inline result<void> replace_small(std::byte *p, std::size_t bytes) noexcept {
    return checked::VirtualAlloc2(nullptr, p, bytes, MEM_RESERVE | MEM_COMMIT | MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, nullptr, 0)
        .transform([](void *) {});
}

[[=std::meta::effects::trusted, =std::meta::effects::performs{}]]
inline SYSTEM_INFO system_info() noexcept {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    return info;
}

inline std::uint64_t private_bytes() noexcept {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof pmc;
    if (!checked::K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&pmc),
                                          sizeof pmc))
        return 0;
    return pmc.PrivateUsage;
}

[[=std::meta::effects::trusted, =std::meta::effects::performs{}]]
inline void prefetch(std::span<const std::span<const std::byte>> ranges) noexcept {
    std::array<WIN32_MEMORY_RANGE_ENTRY, 64> entries{};
    std::size_t n = 0;
    for (auto r : ranges) {
        if (n == entries.size())
            break;
        entries[n++] = {const_cast<std::byte *>(r.data()), r.size()};
    }
    if (n != 0)
        (void)checked::PrefetchVirtualMemory(GetCurrentProcess(), n, entries.data(), 0);
}
}

export namespace hoshino::memory {
enum class error { reserve_failed, commit_failed, capacity_exhausted };
using win32::page_size;
inline std::size_t allocation_granularity() noexcept { return native::system_info().dwAllocationGranularity; }
inline std::uint64_t private_bytes() noexcept { return native::private_bytes(); }
inline void prefetch(std::span<const std::span<const std::byte>> ranges) noexcept { native::prefetch(ranges); }
inline std::size_t large_page_size() noexcept {
    static const std::size_t size = native::enable_lock_memory() ? native::large_page_minimum() : 0;
    return size;
}
inline auto reserve(std::size_t bytes) noexcept { return native::reserve(bytes, allocation_granularity()); }
inline auto commit(std::byte *at, std::size_t bytes) noexcept { return native::commit(at, bytes); }
inline void release(void *at) noexcept { if (at) native::release(static_cast<std::byte *>(at)); }
struct block { std::byte *data; std::size_t bytes; bool large; };
inline result<block> allocate(std::size_t bytes, bool large = false) noexcept {
    if (large) {
        // large_page_size() enables SeLockMemoryPrivilege once; without it MEM_LARGE_PAGES fails.
        const auto page = large_page_size();
        if (page && bytes <= std::numeric_limits<std::size_t>::max() - (page - 1)) {
            const auto rounded = (bytes + page - 1) / page * page;
            if (auto p = native::checked::VirtualAlloc(nullptr, rounded, MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES, PAGE_READWRITE))
                return block{static_cast<std::byte *>(*p), rounded, true};
        }
    }
    return native::checked::VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)
        .transform([bytes](void *p){ return block{static_cast<std::byte *>(p), bytes, false}; });
}
inline constexpr std::size_t commit_step = 64u * 1024u;

// Owns one reservation. Move-only; the destructor releases it.
template<class E = error> class reservation {
public:
    reservation() = default;
    reservation(reservation &&) noexcept = default;
    reservation &operator=(reservation &&) noexcept = default;

    // Reservation alone commits no pages.
    inline static result<reservation,E> open(std::size_t bytes, bool large = false) noexcept {
        return open_aligned(bytes, large ? large_page_size() : 0);
    }
    // Resolve privilege and granularity once at world creation, before simulation.
    inline static result<reservation,E> open_aligned(std::size_t bytes, std::size_t page) noexcept {
        const auto alignment = page ? page : allocation_granularity();
        if (!bytes || bytes > std::numeric_limits<std::size_t>::max() - (alignment - 1))
            return std::unexpected(E::capacity_exhausted);
        if (const std::size_t g = page; g != 0) {
            const std::size_t rounded = (std::max<std::size_t>(bytes, 1) + g - 1) / g * g;
            return native::reserve_placeholder(rounded, g).transform_error([](auto){return E::reserve_failed;}).transform(
                [&](std::byte *p) { return reservation(p, release_reservation{g, 0, rounded}, rounded); });
        }
        return native::reserve((bytes + alignment - 1) / alignment * alignment, commit_step).transform_error([](auto){return E::reserve_failed;}).transform([&](std::byte *p) {
            const std::size_t g = allocation_granularity();
            return reservation(p, release_reservation{}, (bytes + g - 1) / g * g);
        });
    }
    // Committed bytes that are backed by large pages.
    inline std::size_t large_bytes() const noexcept { return large_bytes_; }

    inline std::byte *data() const noexcept { return base_.get(); }
    inline std::size_t reserved() const noexcept { return reserved_; }
    inline std::size_t committed() const noexcept { return committed_; }

    // Commits at least the first `bytes` bytes. Already committed bytes cost one comparison.
    inline result<void,E> ensure(std::size_t bytes) noexcept {
        if (bytes <= committed_) [[likely]]
            return {};
        return grow(bytes);
    }

    inline void decommit_all() noexcept {
        if (base_.get_deleter().granule != 0)
            return; // large-page granules stay committed
        if (committed_ != 0)
            native::decommit(base_.get(), committed_);
        committed_ = 0;
    }

private:
    inline result<void,E> grow(std::size_t bytes) noexcept {
        if (bytes > reserved_)
            return std::unexpected(E::capacity_exhausted);
        if (release_reservation &d = base_.get_deleter(); d.granule != 0) {
            while (committed_ < bytes) {
                auto at = base_.get() + committed_;
                const bool split = committed_ + d.granule < reserved_;
                if (split && !d.split && !native::split_placeholder(at, d.granule))
                    return std::unexpected(E::commit_failed);
                d.split = split;
                const bool used_large = native::replace_large(at, d.granule).has_value();
                if (!used_large && !native::replace_small(at, d.granule))
                    return std::unexpected(E::commit_failed);
                d.split = false;
                committed_ += d.granule;
                d.granules = committed_ / d.granule;
                if (used_large)
                    large_bytes_ += d.granule;
            }
            return {};
        }
        const std::size_t target = std::min(reserved_, (bytes + commit_step - 1) / commit_step * commit_step);
        if (!native::commit(base_.get() + committed_, target - committed_))
            return std::unexpected(E::commit_failed);
        committed_ = target;
        return {};
    }

    // Plain reservations are one region. A large-page reservation is `granules` committed
    // granules, each its own region after the split, and then the rest of the placeholder.
    struct release_reservation {
        std::size_t granule = 0;
        std::size_t granules = 0;
        std::size_t reserved = 0;
        bool split = false;
        inline void operator()(std::byte *p) const noexcept {
            if (granule == 0) {
                native::release(p);
                return;
            }
            for (std::size_t k = 0; k < granules; ++k)
                native::release(p + k * granule);
            if (split) native::release(p + (granules + 1) * granule);
            if (granules * granule < reserved)
                native::release(p + granules * granule);
        }
    };
    inline reservation(std::byte *p, release_reservation d, std::size_t reserved) noexcept
        : base_(p, d), reserved_(reserved) {}
    std::unique_ptr<std::byte, release_reservation> base_;
    std::size_t reserved_ = 0;
    std::size_t committed_ = 0;
    std::size_t large_bytes_ = 0;
};

template <class T>
concept slab_element = std::is_trivially_copyable_v<T> && std::is_implicit_lifetime_v<T> &&
                       alignof(T) <= 64;

template <slab_element T, class E = error> class slab {
public:
    slab() = default;
    slab(slab &&) noexcept = default;
    slab &operator=(slab &&) noexcept = default;

    inline static result<slab,E> open(std::size_t capacity, std::size_t colour = 0) noexcept {
        const std::size_t offset = (colour % 8u) * 512u;
        if (capacity > (std::numeric_limits<std::size_t>::max() - offset) / sizeof(T))
            return std::unexpected(E::capacity_exhausted);
        return reservation<E>::open_aligned(std::max<std::size_t>(1, offset + capacity * sizeof(T)), 0).transform([&](reservation<E> &&r) {
            slab s;
            s.offset_ = offset;
            s.capacity_ = capacity;
            s.storage_ = std::move(r);
            return s;
        });
    }

    inline std::size_t capacity() const noexcept { return capacity_; }
    inline std::size_t committed() const noexcept { return committed_; }

    // Commits pages for the first `count` elements.
    inline result<void,E> ensure(std::size_t count) noexcept {
        if (count <= committed_) [[likely]]
            return {};
        return grow(count);
    }

    inline T *data() noexcept { return storage_.data() ? reinterpret_cast<T *>(storage_.data() + offset_) : nullptr; }
    inline const T *data() const noexcept { return storage_.data() ? reinterpret_cast<const T *>(storage_.data() + offset_) : nullptr; }
    inline T &operator[](std::size_t i) noexcept pre(i < committed_) { return data()[i]; }
    inline const T &operator[](std::size_t i) const noexcept pre(i < committed_) { return data()[i]; }
    inline std::span<T> view(std::size_t count) noexcept pre(count <= committed_) { return {data(), count}; }
    inline std::span<const T> view(std::size_t count) const noexcept pre(count <= committed_) {
        return {data(), count};
    }
    // Committed bytes, for snapshots and footprint audits.
    inline std::size_t committed_bytes() const noexcept { return storage_.committed(); }

    // Zeroes nothing and releases every page; element values are gone (pages come back zeroed).
    inline void decommit_all() noexcept {
        storage_.decommit_all();
        committed_ = 0;
    }

private:
    inline result<void,E> grow(std::size_t count) noexcept {
        if (count > capacity_)
            return std::unexpected(E::capacity_exhausted);
        storage_.ensure(offset_ + count * sizeof(T))??;
        const std::size_t usable = std::min(capacity_, (storage_.committed() - offset_) / sizeof(T));
        // The new pages hold zero bytes, a valid T for every slab_element.
        if (usable > committed_)
            (void)std::start_lifetime_as_array<T>(data() + committed_, usable - committed_);
        committed_ = usable;
        return {};
    }

    reservation<E> storage_;
    std::size_t offset_ = 0;
    std::size_t capacity_ = 0;
    std::size_t committed_ = 0;
};
}

export namespace hoshino {
// Disjoint ranges. A masked tail never touches bytes beyond either span.
[[gnu::always_inline]] inline void copy_bytes_avx512(std::byte *dst, const std::byte *src, std::size_t n) noexcept {
    if (__builtin_constant_p(n)) {
        if (n) std::memcpy(dst, src, n);
        return;
    }
    while (n >= 64) {
        _mm512_storeu_si512(dst, _mm512_loadu_si512(src));
        dst += 64;
        src += 64;
        n -= 64;
    }
    if (n != 0) {
        const __mmask64 m = tail_mask(n);
        _mm512_mask_storeu_epi8(dst, m, _mm512_maskz_loadu_epi8(m, src));
    }
}
}
export namespace hoshino::memory {
// Fallible, fixed-size startup storage. Factories construct nonmovable values in place.
struct allocation_status { bool failed{}; std::size_t bytes{}; };
template <class T> class fixed_array {
public:
    fixed_array() = default;
    // A shared startup result lets nested pools stop on the first failure.
    explicit fixed_array(std::size_t n, allocation_status *status = nullptr) {
        if (auto p = allocate(n, status)) {
            if constexpr (std::same_as<T, std::byte>) ::new (p) T[n];
            else ::new (p) T[n]{};
            own_.get_deleter().constructed = n;
        }
    }
    // n elements, element i constructed in place from make(i) (guaranteed elision, so T need not be movable).
    template <class Make>
        requires std::invocable<Make &, std::size_t>
    fixed_array(std::size_t n, Make &&make) : fixed_array(n, nullptr, std::forward<Make>(make)) {}
    // The fallible form of the above: on allocation failure it sets status->failed and stays
    // empty, so a whole startup can allocate and check once. Elements are built in place.
    template <class Make>
        requires std::invocable<Make &, std::size_t>
    fixed_array(std::size_t n, allocation_status *status, Make &&make) {
        if (auto p = allocate(n, status)) {
            auto &i = own_.get_deleter().constructed;
            for (; i < n; ++i) ::new (static_cast<void *>(p + i)) T(make(i));
        }
    }
    static hoshino::result<fixed_array> open(std::size_t n) noexcept {
        static_assert(std::is_nothrow_default_constructible_v<T>);
        allocation_status status;
        fixed_array out(n, &status);
        if (status.failed) return std::unexpected(std::make_error_code(std::errc::not_enough_memory));
        return out;
    }
    // When the OS still owns a pending write, freeing its buffer is unsafe.
    void abandon() noexcept requires std::is_trivially_destructible_v<T> {
        (void)own_.release();
        own_.get_deleter().constructed = 0;
    }
    fixed_array(fixed_array &&other) noexcept : own_(std::exchange(other.own_, {})) {}
    fixed_array &operator=(fixed_array &&other) noexcept {
        own_ = std::exchange(other.own_, {});
        return *this;
    }

    auto get(this auto &&self) noexcept { return self.data(); }
    explicit operator bool() const noexcept { return data() != nullptr; }
    inline auto &operator[](this auto &&self, std::size_t i) noexcept pre(i < self.size()) { return self.data()[i]; }
    inline std::size_t size() const noexcept { return own_.get_deleter().constructed; }
    inline T *data() noexcept { return own_.get(); }
    inline const T *data() const noexcept { return own_.get(); }
    inline auto begin(this auto &&self) noexcept { return self.data(); }
    inline auto end(this auto &&self) noexcept { return self.data() + self.size(); }
    inline operator std::span<T>() noexcept { return {data(), size()}; }
    inline operator std::span<const T>() const noexcept { return {data(), size()}; }
    inline std::span<T> window(std::size_t offset, std::size_t count) noexcept
        pre(offset <= size() && count <= size() - offset) {
        return std::span<T>(*this).subspan(offset, count);
    }

private:
    T *allocate(std::size_t n, allocation_status *status) noexcept {
        if (!n || (status && status->failed)) return nullptr;
        void *raw = nullptr;
        if (n <= std::numeric_limits<std::ptrdiff_t>::max() / sizeof(T)) {
            if constexpr (alignof(T) > __STDCPP_DEFAULT_NEW_ALIGNMENT__)
                raw = ::operator new(n * sizeof(T), std::align_val_t{alignof(T)}, std::nothrow);
            else
                raw = ::operator new(n * sizeof(T), std::nothrow);
        }
        if (!raw) {
            if (status) status->failed = true;
            return nullptr;
        }
        if (status) status->bytes += n * sizeof(T);
        own_.reset(static_cast<T *>(raw));
        return own_.get();
    }
    // This count is both the initialized prefix on failure and the public size on success.
    struct release {
        std::size_t constructed = 0;
        void operator()(T *p) const noexcept {
            for (auto i = constructed; i; ) std::destroy_at(p + --i);
            if constexpr (alignof(T) > __STDCPP_DEFAULT_NEW_ALIGNMENT__)
                ::operator delete(p, std::align_val_t{alignof(T)});
            else
                ::operator delete(p);
        }
    };
    std::unique_ptr<T, release> own_{nullptr, release{}};
};
static_assert(sizeof(fixed_array<std::byte>) == 2 * sizeof(void *));
}
