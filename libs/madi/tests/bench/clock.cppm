export module madi_bench_tests.clock;
import madi.bench;
import madi;

export namespace tests::clock {
// Restores the clock chosen at startup when a case switches it.
struct restore {
    madi::bench::clock_source saved = madi::bench::clock().source;
    ~restore() { (void)madi::bench::use_clock(saved); }
};

[[=madi::Suite{"clock", "starts on the TSC when the processor has an invariant one"}]] void startup() {
    const auto &c = madi::bench::clock();
    madi::EXPECT!(c.frequency_hz > 0.0);
    madi::EXPECT!(c.ns_per_tick > 0.0);
    if (c.tsc_available)
        madi::EXPECT!(c.source == madi::bench::clock_source::tsc);
    else
        madi::EXPECT!(c.source == madi::bench::clock_source::qpc);
}

[[=madi::Suite{"clock", "frequency agrees with QueryPerformanceCounter"}]] void frequency(restore &) {
    for (auto source : {madi::bench::clock_source::tsc, madi::bench::clock_source::qpc}) {
        if (source == madi::bench::clock_source::tsc && !madi::bench::clock().tsc_available)
            continue;
        madi::REQUIRE!(madi::bench::use_clock(source).has_value());
        const auto before = std::chrono::steady_clock::now();
        const auto deadline = before + std::chrono::milliseconds(20);
        auto timed = madi::bench::measure(
            [&] {
                while (std::chrono::steady_clock::now() < deadline) {
                }
            },
            madi::bench::fixed(1));
        const auto after = std::chrono::steady_clock::now();
        madi::REQUIRE!(timed.has_value());
        const double outer = std::chrono::duration<double, std::nano>(after - before).count();
        madi::EXPECT!(timed->ns_per_op <= outer * 1.001 + 100.0);
        madi::EXPECT!(timed->ns_per_op >= outer * 0.99 - 100.0);
    }
}

[[=madi::Suite{"clock", "use_clock switches the source and recalibrates"}]] void switching(restore &) {
    auto q = madi::bench::use_clock(madi::bench::clock_source::qpc);
    madi::REQUIRE!(q.has_value());
    madi::EXPECT!(madi::bench::clock().source == madi::bench::clock_source::qpc);
    madi::EXPECT!(q->exact);
    if (madi::bench::clock().tsc_available) {
        auto t = madi::bench::use_clock(madi::bench::clock_source::tsc);
        madi::REQUIRE!(t.has_value());
        madi::EXPECT!(madi::bench::clock().source == madi::bench::clock_source::tsc);
        // A serialized read pair costs tens of cycles, never zero and never a microsecond.
        madi::EXPECT!(t->overhead > 0.0);
        madi::EXPECT!(t->quantum >= 1u);
        madi::EXPECT!(static_cast<double>(t->overhead) * t->ns_per_tick < 1000.0);
    } else {
        madi::EXPECT_MATCH!(madi::bench::use_clock(madi::bench::clock_source::tsc),
                            {.error: madi::bench::error::clock_unavailable});
    }
}

[[=madi::Suite{"clock", "the sample reports the subtracted overhead"}]] void reported() {
    auto r = madi::bench::measure([] {}, madi::bench::fixed(16));
    madi::REQUIRE!(r.has_value());
    madi::EXPECT!(r->overhead_ns == madi::bench::clock().overhead * madi::bench::clock().ns_per_tick);
    madi::EXPECT!(r->ns_per_op >= 0.0);
}
}
