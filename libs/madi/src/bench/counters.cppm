export module madi.bench:counters;
import std;
import :api;
import :clock;

extern "C" {
extern constinit thread_local std::uint64_t madi_alloc_calls, madi_free_calls, madi_alloc_bytes;
extern bool madi_alloc_linked;
extern constinit thread_local std::size_t madi_fail_nothrow;
}

export namespace madi::bench {
// Test-only, thread-local failure of the nth subsequent nothrow new.
struct fail_nothrow {
    explicit fail_nothrow(std::size_t nth) noexcept : previous(std::exchange(madi_fail_nothrow,nth)) {}
    fail_nothrow(const fail_nothrow&) = delete;
    ~fail_nothrow() { madi_fail_nothrow = previous; }
private:
    std::size_t previous;
};

struct counts {
    double ns;                       // wall time of the region on the active clock
    std::uint64_t thread_cycles;     // QueryThreadCycleTime: cycles charged to this thread
    std::uint64_t context_switches;  // times this thread was switched out during the region
    std::uint64_t allocations, frees, allocated_bytes;
    bool allocations_tracked;        // madi::alloc is linked; otherwise the three are 0
};
// Whether this program links madi::alloc.
[[=std::meta::effects::performs{std::meta::effect_class::static_read}]]
bool allocations_tracked() noexcept;

// A region between start() and stop() on one thread. stop() is explicit and returns the counts
// as a value; the destructor only ends thread profiling left running by an early return.
class scope {
  public:
    scope() = default;
    scope(const scope &) = delete;
    scope &operator=(const scope &) = delete;
    ~scope();
    result<void> start() noexcept;
    result<counts> stop() noexcept;

  private:
    void *profiling_ = nullptr;
    std::uint64_t cycles_ = 0, ticks_ = 0, allocs_ = 0, frees_ = 0, bytes_ = 0;
    bool running_ = false;
};

template <class F> result<counts> count(F &&fn) noexcept(noexcept(fn())) {
    scope s;
    s.start()??;
    fn();
    return s.stop();
}
}
