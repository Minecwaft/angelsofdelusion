export module madi_bench_tests.counters;
import madi.bench;
import madi;

namespace counters_support {
struct world {
    std::array<float, 1024> x{}, y{}, vx{}, vy{};
    void tick() noexcept {
        constexpr float dt = 1.0f / 60.0f;
        for (std::size_t i = 0; i < x.size(); ++i) {
            vy[i] -= 9.81f * dt;
            x[i] += vx[i] * dt;
            y[i] += vy[i] * dt;
        }
    }
};
template <class T> void escape(T *p) noexcept { madi::bench::do_not_optimize!(p); }
struct alignas(128) wide {
    char bytes[128];
};
}

export namespace tests::counters {
using namespace counters_support;
[[=madi::Suite{"counters", "madi::alloc is linked"}]] void linked() {
    madi::EXPECT!(madi::bench::allocations_tracked());
}

[[=madi::Suite{"counters", "a 60-tick loop allocates nothing"}]] void zero_allocation_audit() {
    static world w;
    auto c = madi::bench::count([] {
        for (int tick = 0; tick < 60; ++tick)
            w.tick();
        madi::bench::do_not_optimize!(w.y[17]);
    });
    madi::REQUIRE!(c.has_value());
    madi::EXPECT!(c->allocations_tracked);
    madi::EXPECT!(c->allocations == 0u);
    madi::EXPECT!(c->frees == 0u);
    madi::EXPECT!(c->ns > 0.0);
    madi::EXPECT!(c->thread_cycles > 0u);
}

[[=madi::Suite{"counters", "each allocation path is counted once"}]] void paths() {
    auto c = madi::bench::count([] {
        int *p = new int(1);
        escape(p);
        delete p;
        wide *w = new wide;
        escape(w);
        delete w;
        std::vector<int> v(100);
        escape(v.data());
        void *m = std::malloc(24);
        escape(m);
        m = std::realloc(m, 48);
        escape(m);
        std::free(m);
    });
    madi::REQUIRE!(c.has_value());
    madi::EXPECT!(c->allocations == 5u);
    madi::EXPECT!(c->frees == 4u); // realloc's old block is released inside the CRT
    madi::EXPECT!(c->allocated_bytes == sizeof(int) + sizeof(wide) + 100 * sizeof(int) + 24 + 48);
}

[[=madi::Suite{"counters", "scope rejects misuse"}]] void misuse() {
    madi::bench::scope s;
    madi::EXPECT_MATCH!(s.stop(), {.error: madi::bench::error::scope_not_running});
    madi::REQUIRE!(s.start().has_value());
    madi::EXPECT_MATCH!(s.start(), {.error: madi::bench::error::scope_running});
    madi::EXPECT!(s.stop().has_value());
}

// Another thread's allocations do not count: the counters are per thread. The worker exists
// before the scope starts, because std::thread allocates its state block on the creating thread.
[[=madi::Suite{"counters", "counts belong to the calling thread"}]] void per_thread() {
    std::atomic<int> phase{0};
    std::thread worker([&] {
        while (phase.load(std::memory_order_acquire) != 1) {
        }
        int *p = new int(2);
        escape(p);
        delete p;
        phase.store(2, std::memory_order_release);
    });
    madi::bench::scope s;
    madi::REQUIRE!(s.start().has_value());
    phase.store(1, std::memory_order_release);
    while (phase.load(std::memory_order_acquire) != 2) {
    }
    auto c = s.stop();
    worker.join();
    madi::REQUIRE!(c.has_value());
    madi::EXPECT!(c->allocations == 0u);
}
}
