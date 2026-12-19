import std;

extern "C" {
extern constinit thread_local std::uint64_t madi_alloc_calls, madi_free_calls, madi_alloc_bytes;
extern bool madi_alloc_linked;
extern constinit thread_local std::size_t madi_fail_nothrow;

void *__real_malloc(std::size_t);
void *__real_calloc(std::size_t, std::size_t);
void *__real_realloc(void *, std::size_t);
void __real_free(void *);
void *__real__aligned_malloc(std::size_t, std::size_t);
void *__real__aligned_realloc(void *, std::size_t, std::size_t);
void __real__aligned_free(void *);
}

namespace {
inline void allocated(std::size_t bytes) noexcept {
    ++madi_alloc_calls;
    madi_alloc_bytes += bytes;
}
inline void freed(void *p) noexcept {
    if (p)
        ++madi_free_calls;
}
// Set during static initialization, before main.
[[maybe_unused]] const bool linked = (madi_alloc_linked = true);
}

extern "C" {
void *__wrap_malloc(std::size_t n) {
    allocated(n);
    return __real_malloc(n);
}
void *__wrap_calloc(std::size_t count, std::size_t size) {
    allocated(count * size);
    return __real_calloc(count, size);
}
// realloc(p, n) counts as one allocation of n bytes; realloc(p, 0) as a free.
void *__wrap_realloc(void *p, std::size_t n) {
    if (n)
        allocated(n);
    else
        freed(p);
    return __real_realloc(p, n);
}
void __wrap_free(void *p) {
    freed(p);
    __real_free(p);
}
void *__wrap__aligned_malloc(std::size_t n, std::size_t alignment) {
    allocated(n);
    return __real__aligned_malloc(n, alignment);
}
void *__wrap__aligned_realloc(void *p, std::size_t n, std::size_t alignment) {
    if (n)
        allocated(n);
    else
        freed(p);
    return __real__aligned_realloc(p, n, alignment);
}
void __wrap__aligned_free(void *p) {
    freed(p);
    __real__aligned_free(p);
}
}

namespace {
bool injected_failure() noexcept {
    return madi_fail_nothrow && !--madi_fail_nothrow;
}
void *plain(std::size_t n) noexcept {
    allocated(n);
    return __real_malloc(n ? n : 1);
}
void *aligned(std::size_t n, std::align_val_t a) noexcept {
    allocated(n);
    return __real__aligned_malloc(n ? n : 1, static_cast<std::size_t>(a));
}
void *checked(void *p) noexcept {
    if (!p)
        std::terminate();
    return p;
}
}

void *operator new(std::size_t n) { return checked(plain(n)); }
void *operator new[](std::size_t n) { return checked(plain(n)); }
void *operator new(std::size_t n, const std::nothrow_t &) noexcept { return injected_failure() ? nullptr : plain(n); }
void *operator new[](std::size_t n, const std::nothrow_t &) noexcept { return injected_failure() ? nullptr : plain(n); }
void *operator new(std::size_t n, std::align_val_t a) { return checked(aligned(n, a)); }
void *operator new[](std::size_t n, std::align_val_t a) { return checked(aligned(n, a)); }
void *operator new(std::size_t n, std::align_val_t a, const std::nothrow_t &) noexcept { return injected_failure() ? nullptr : aligned(n, a); }
void *operator new[](std::size_t n, std::align_val_t a, const std::nothrow_t &) noexcept { return injected_failure() ? nullptr : aligned(n, a); }

void operator delete(void *p) noexcept {
    freed(p);
    __real_free(p);
}
void operator delete[](void *p) noexcept {
    freed(p);
    __real_free(p);
}
void operator delete(void *p, std::size_t) noexcept {
    freed(p);
    __real_free(p);
}
void operator delete[](void *p, std::size_t) noexcept {
    freed(p);
    __real_free(p);
}
void operator delete(void *p, const std::nothrow_t &) noexcept {
    freed(p);
    __real_free(p);
}
void operator delete[](void *p, const std::nothrow_t &) noexcept {
    freed(p);
    __real_free(p);
}
void operator delete(void *p, std::align_val_t) noexcept {
    freed(p);
    __real__aligned_free(p);
}
void operator delete[](void *p, std::align_val_t) noexcept {
    freed(p);
    __real__aligned_free(p);
}
void operator delete(void *p, std::size_t, std::align_val_t) noexcept {
    freed(p);
    __real__aligned_free(p);
}
void operator delete[](void *p, std::size_t, std::align_val_t) noexcept {
    freed(p);
    __real__aligned_free(p);
}
void operator delete(void *p, std::align_val_t, const std::nothrow_t &) noexcept {
    freed(p);
    __real__aligned_free(p);
}
void operator delete[](void *p, std::align_val_t, const std::nothrow_t &) noexcept {
    freed(p);
    __real__aligned_free(p);
}
