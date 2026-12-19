export module madi_bench_tests.measure;
import madi.bench;
import madi;

export namespace tests::measure {
struct record {
    std::uint64_t a, b, c;
};

[[=madi::Suite{"measure", "do_not_optimize evaluates once"}]] void once() {
    unsigned count{};
    madi::bench::do_not_optimize!(++count);
    madi::bench::do_not_optimize!(record{count++, 7, 9});
    madi::EXPECT!(count == 2u);
}
[[=madi::Suite{"measure", "do_not_optimize accepts bit-fields and immobile objects"}]] void operands() {
    struct flags {
        unsigned ready : 1;
    } bits{1};
    madi::bench::do_not_optimize!(bits.ready);
    struct immobile {
        immobile() = default;
        immobile(const immobile &) = delete;
    } instance;
    madi::bench::do_not_optimize!(instance);
    madi::EXPECT!(bits.ready == 1u);
}

[[=madi::Suite{"measure", "fixed runs exactly n calls"}]] void fixed_count() {
    unsigned calls{};
    auto single = madi::bench::measure([&] { ++calls; }, madi::bench::fixed(17), 4);
    madi::REQUIRE!(single.has_value());
    madi::EXPECT!(calls == 17u);
    madi::EXPECT!(single->measured_iterations == 17u);
    madi::EXPECT!(single->iterations_per_epoch == 17u);
    madi::EXPECT!(single->epochs == 1u);
    madi::EXPECT!(single->mad_ns_per_op == 0.0);
}

[[=madi::Suite{"measure", "invalid settings are errors, not exceptions"}]] void invalid() {
    using madi::bench::error;
    auto none = [] {};
    madi::EXPECT_MATCH!(madi::bench::measure(none, madi::bench::fixed(0)), {.error: error::zero_iterations});
    madi::EXPECT_MATCH!(madi::bench::measure(none, madi::bench::fixed(1), 0), {.error: error::zero_batch});
    madi::EXPECT_MATCH!(madi::bench::measure(none, madi::bench::adaptive(0)), {.error: error::zero_epochs});
    madi::EXPECT_MATCH!(madi::bench::measure(none, madi::bench::adaptive(madi::bench::max_epochs + 1)),
                        {.error: error::too_many_epochs});
    madi::EXPECT_MATCH!(madi::bench::measure(none, madi::bench::adaptive(1, std::chrono::nanoseconds(0))),
                        {.error: error::nonpositive_time});
    madi::EXPECT_MATCH!(madi::bench::measure(none, madi::bench::adaptive(), 0), {.error: error::zero_batch});
}

[[=madi::Suite{"measure", "every error has a message"}]] constexpr void messages() {
    template for (constexpr auto e : std::define_static_array(std::meta::enumerators_of(^^madi::bench::error)))
        madi::EXPECT!(madi::bench::message([:e:]) != "unknown madi.bench error");
}

[[=madi::Suite{"measure", "noexcept follows the workload"}]] void noexcept_follows() {
    auto safe = []() noexcept {};
    auto risky = [] {};
    madi::EXPECT!(noexcept(madi::bench::measure(safe, madi::bench::fixed(1))));
    madi::EXPECT!(!noexcept(madi::bench::measure(risky, madi::bench::fixed(1))));
}

[[=madi::Suite{"measure", "adaptive calibrates one count for every epoch"}]] void adaptive_count() {
    unsigned calls{};
    auto many = madi::bench::measure(
        [&] {
            ++calls;
            madi::bench::do_not_optimize!(calls);
        },
        madi::bench::adaptive(4, std::chrono::microseconds(25)));
    madi::REQUIRE!(many.has_value());
    madi::EXPECT!(many->epochs == 4u);
    madi::EXPECT!(many->iterations_per_epoch > 1u);
    madi::EXPECT!(many->measured_iterations == 4 * many->iterations_per_epoch);
    madi::EXPECT!(calls > many->measured_iterations); // calibration calls come first
    madi::EXPECT!(many->mad_ns_per_op >= 0.0);
    madi::EXPECT!(many->ns_per_op > 0.0);
}

// A sustained dependent kernel amortizes the outer clock reads and the conversion, so the
// per-op time agrees with an independent steady_clock reference after dividing by the batch.
[[=madi::Suite{"measure", "batch normalization agrees with an outer clock"}]] void batch() {
    std::uint64_t value = 17;
    constexpr std::uint64_t n = 8'000'000, per_call = 7;
    const auto before = std::chrono::steady_clock::now();
    auto run = madi::bench::measure(
        [&] {
            value ^= value << 13;
            value ^= value >> 7;
            value ^= value << 17;
        },
        madi::bench::fixed(n), per_call);
    madi::bench::do_not_optimize!(value);
    const auto after = std::chrono::steady_clock::now();
    madi::REQUIRE!(run.has_value());
    const double reference = std::chrono::duration<double, std::nano>(after - before).count() / n / per_call;
    madi::EXPECT!(std::abs(run->ns_per_op / reference - 1.0) < 0.03);
}
}

export namespace tests::measure_adaptive {
[[=madi::Suite{"measure", "adaptive settings are validated"}]] void validated() {
    using madi::bench::error;
    auto none = [] {};
    madi::bench::adaptive inverted{};
    inverted.max_time = std::chrono::microseconds(10);
    madi::EXPECT_MATCH!(madi::bench::measure(none, inverted), {.error: error::invalid_time_bounds});
    madi::bench::adaptive resampled{};
    resampled.resamples = madi::bench::stats::max_resamples + 1;
    madi::EXPECT_MATCH!(madi::bench::measure(none, resampled), {.error: error::too_many_resamples});
    madi::bench::adaptive negative{};
    negative.target_rel_mad = -0.1;
    madi::EXPECT_MATCH!(madi::bench::measure(none, negative), {.error: error::invalid_target});
}

[[=madi::Suite{"measure", "warm-up epochs run but are not reported"}]] void warmup() {
    unsigned calls{};
    madi::bench::adaptive a{3, std::chrono::microseconds(20)};
    a.warmup = 2;
    auto r = madi::bench::measure(
        [&] {
            ++calls;
            madi::bench::do_not_optimize!(calls);
        },
        a);
    madi::REQUIRE!(r.has_value());
    madi::EXPECT!(r->epochs == 3u);
    madi::EXPECT!(r->warmup_epochs == 2u);
    madi::EXPECT!(calls >= 5 * r->iterations_per_epoch);
}

[[=madi::Suite{"measure", "the summary is ordered"}]] void ordered() {
    std::uint64_t x = 1;
    auto r = madi::bench::measure(
        [&] {
            x = x * 6364136223846793005u + 1;
            madi::bench::do_not_optimize!(x);
        },
        madi::bench::adaptive{31, std::chrono::microseconds(50)});
    madi::REQUIRE!(r.has_value());
    madi::EXPECT!(r->min_ns <= r->p05_ns);
    madi::EXPECT!(r->p05_ns <= r->ns_per_op);
    madi::EXPECT!(r->ns_per_op <= r->p95_ns);
    madi::EXPECT!(r->p95_ns <= r->max_ns);
    madi::EXPECT!(r->ci_low_ns <= r->ns_per_op);
    madi::EXPECT!(r->ns_per_op <= r->ci_high_ns);
    madi::EXPECT!(r->low_outliers + r->high_outliers < 31u);
}

[[=madi::Suite{"measure", "the relative-MAD stop rule adds epochs"}]] void stop_rule() {
    auto work = [] {
        static std::uint64_t x = 3;
        x ^= x << 7;
        madi::bench::do_not_optimize!(x);
    };
    madi::bench::adaptive easy{5, std::chrono::microseconds(20)};
    easy.target_rel_mad = 1.0; // 100%: always met
    auto e = madi::bench::measure(work, easy);
    madi::REQUIRE!(e.has_value());
    madi::EXPECT!(e->epochs == 5u);
    madi::bench::adaptive hard{5, std::chrono::microseconds(20)};
    hard.target_rel_mad = 1e-12;
    hard.max_time = std::chrono::milliseconds(2);
    auto h = madi::bench::measure(work, hard);
    madi::REQUIRE!(h.has_value());
    madi::EXPECT!(h->epochs > 5u || h->mad_ns_per_op == 0.0);
    madi::EXPECT!(h->epochs <= madi::bench::max_epochs);
}
}

export namespace tests::measure_authoring {
[[=madi::Suite{"measure", "before_epoch runs untimed before every epoch"}]] void before_epoch() {
    unsigned resets = 0;
    std::uint64_t x = 1;
    madi::bench::adaptive a{4, std::chrono::microseconds(20)};
    a.warmup = 1;
    auto r = madi::bench::measure(
        [&] {
            x = x * 3 + 1;
            madi::bench::do_not_optimize!(x);
        },
        a, 1, [&]() noexcept { ++resets; });
    madi::REQUIRE!(r.has_value());
    madi::EXPECT!(resets >= 6u);
}

// Twice the dependent work must measure close to twice; the interleaved ratio is the median
// of per-epoch ratios, so its interval must bracket it.
[[=madi::Suite{"measure", "measure_pair reports the ratio of interleaved epochs"}]] void pair() {
    std::uint64_t x = 3;
    auto once = [&] {
        x ^= x << 13, x ^= x >> 7, x ^= x << 17;
        madi::bench::do_not_optimize!(x);
    };
    auto twice = [&] {
        once();
        once();
    };
    auto r = madi::bench::measure_pair(once, twice, madi::bench::adaptive{21, std::chrono::microseconds(100)});
    madi::REQUIRE!(r.has_value());
    madi::EXPECT!(r->baseline.epochs == 21u);
    madi::EXPECT!(r->subject.epochs == 21u);
    madi::EXPECT!(r->ratio > 1.6);
    madi::EXPECT!(r->ratio < 2.4);
    madi::EXPECT!(r->ratio_ci_low <= r->ratio);
    madi::EXPECT!(r->ratio <= r->ratio_ci_high);
}

[[=madi::Suite{"measure", "measure_pair validates like measure"}]] void pair_invalid() {
    auto none = [] {};
    madi::EXPECT_MATCH!(madi::bench::measure_pair(none, none, madi::bench::adaptive{0}), {.error: madi::bench::error::zero_epochs});
    madi::EXPECT_MATCH!(madi::bench::measure_pair(none, none, {}, 0), {.error: madi::bench::error::zero_batch});
}
}
