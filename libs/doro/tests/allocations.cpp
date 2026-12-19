#include <cstdlib>
#include <new>
#include <malloc.h>
namespace {
constinit thread_local bool tracking;
constinit thread_local unsigned allocations;
void count() noexcept {
    if (tracking)
        ++allocations;
}
void *allocate(std::size_t n) {
    count();
    if (auto p = std::malloc(n ? n : 1))
        return p;
    throw std::bad_alloc{};
}
}
void begin_allocations() noexcept {
    allocations = 0;
    tracking = true;
}
unsigned end_allocations() noexcept {
    tracking = false;
    return allocations;
}
void *operator new(std::size_t n) {
    return allocate(n);
}
void *operator new[](std::size_t n) {
    return allocate(n);
}
void operator delete(void *p) noexcept {
    std::free(p);
}
void operator delete[](void *p) noexcept {
    std::free(p);
}
void operator delete(void *p, std::size_t) noexcept {
    std::free(p);
}
void operator delete[](void *p, std::size_t) noexcept {
    std::free(p);
}
void *operator new(std::size_t n, std::align_val_t a) {
    count();
    if (auto p = _aligned_malloc(n ? n : 1, static_cast<std::size_t>(a)))
        return p;
    throw std::bad_alloc{};
}
void *operator new[](std::size_t n, std::align_val_t a) {
    return ::operator new(n, a);
}
void operator delete(void *p, std::align_val_t) noexcept {
    _aligned_free(p);
}
void operator delete[](void *p, std::align_val_t) noexcept {
    _aligned_free(p);
}
void operator delete(void *p, std::size_t, std::align_val_t) noexcept {
    _aligned_free(p);
}
void operator delete[](void *p, std::size_t, std::align_val_t) noexcept {
    _aligned_free(p);
}
