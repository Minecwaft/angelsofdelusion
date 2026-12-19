export module madi.bench:measure;
import std;
import :api;
import :clock;
import :stats;

namespace madi::bench::detail {
namespace effects = std::meta::effects;

// Keep statistics off the timed loop's stack frame.
sample summarize(std::span<const double> per_op, std::uint64_t count, std::size_t warmup, std::size_t resamples,
                 std::uint64_t seed) noexcept;
// Count measured epochs only. Setup, calibration and warmup would skew the counters.
void counted_begin() noexcept;
void counted_end() noexcept;
void counted_finish() noexcept;

// Empty assembly constrains the compiler without executing an instruction.
template <class T>
[[gnu::always_inline]] [[=effects::trusted, =effects::performs{std::meta::effect_class::none}]]
inline void observe(const T &value) noexcept {
    if constexpr (std::is_scalar_v<T> && sizeof(T) <= sizeof(void *))
        asm volatile("" : : "r,m"(value) : "memory");
    else
        asm volatile("" : : "m"(value) : "memory");
}

// Makes `value` opaque to the optimizer once: it may have been rewritten. cases{} rows go
// through this before timing so the body cannot fold them as constants.
template <class T>
[[gnu::always_inline]] [[=effects::trusted, =effects::performs{std::meta::effect_class::none}]]
inline void hide(T &value) noexcept {
    asm volatile("" : "+m"(value));
}
[[gnu::always_inline]] [[=effects::trusted, =effects::performs{std::meta::effect_class::none}]]
inline void clobber_memory() noexcept { asm volatile("" : : : "memory"); }
}

export namespace madi::bench {
template <class T> __macro do_not_optimize(const T &value) {
    constexpr auto observe = std::meta::substitute(^^detail::observe, {std::meta::dealias(^^T)});
    return ^^{ ${observe}((${value})) };
}
// clobber!(): every object in memory may have been read and written, so earlier stores stay.
__macro clobber() {
    constexpr auto barrier = ^^detail::clobber_memory;
    return ^^{ ${barrier}() };
}
}

namespace madi::bench::detail {
// The interleaved pair's summary: both samples and the ratio of per-epoch medians.
pair_sample summarize_pair(std::span<const double> baseline, std::span<const double> subject, std::uint64_t count_a,
                           std::uint64_t count_b, std::size_t warmup, std::size_t resamples) noexcept;

struct no_reset {
    constexpr void operator()() const noexcept {}
};
constexpr result<void> validate(const adaptive &s, std::uint64_t batch) noexcept {
    if (!s.epochs)
        return std::unexpected(error::zero_epochs);
    if (s.epochs > max_epochs)
        return std::unexpected(error::too_many_epochs);
    if (s.min_time.count() <= 0)
        return std::unexpected(error::nonpositive_time);
    if (s.max_time < s.min_time)
        return std::unexpected(error::invalid_time_bounds);
    if (s.resamples > stats::max_resamples)
        return std::unexpected(error::too_many_resamples);
    if (!(s.target_rel_mad >= 0.0) || s.target_rel_mad == std::numeric_limits<double>::infinity())
        return std::unexpected(error::invalid_target);
    if (!batch)
        return std::unexpected(error::zero_batch);
    return {};
}

// Grows the per-epoch count geometrically (x2 to x16) until one epoch lasts `target` ticks.
// `reset` runs untimed before every epoch, calibration included.
template <class F, class R>
result<std::uint64_t> calibrate(F &fn, R &reset, double target) noexcept(noexcept(fn()) && noexcept(reset())) {
    const auto limit = std::numeric_limits<std::uint64_t>::max() / max_epochs;
    std::uint64_t count = 1;
    for (;;) {
        reset();
        const auto ticks = epoch(fn, count);
        if (static_cast<double>(ticks) >= target)
            return count;
        if (count == limit)
            return std::unexpected(error::unreachable_duration);
        const auto growth = static_cast<std::uint64_t>(
            std::clamp(std::ceil(target / static_cast<double>(std::max<std::uint64_t>(ticks, 1))), 2.0, 16.0));
        count = count > limit / growth ? limit : count * growth;
    }
}

// Whether the relative-MAD stop rule is met by the first `taken` values.
inline bool settled(std::span<const double> values, double target) noexcept {
    std::array<double, max_epochs> scratch;
    const auto n = values.size();
    std::ranges::copy(values, scratch.begin());
    const double m = stats::median(std::span(scratch).first(n));
    for (std::size_t i = 0; i < n; ++i)
        scratch[i] = std::abs(values[i] - m);
    return m > 0.0 && stats::median(std::span(scratch).first(n)) / m <= target;
}

template <class F, class R>
result<sample> run_adaptive(F &fn, R &reset, const adaptive &settings,
                            std::uint64_t batch) noexcept(noexcept(fn()) && noexcept(reset())) {
    validate(settings, batch)??;
    const double scale = active_clock.ns_per_tick;
    const auto count = calibrate(fn, reset, static_cast<double>(settings.min_time.count()) / scale)??;
    for (std::size_t w = 0; w < settings.warmup; ++w) {
        reset();
        (void)epoch(fn, count);
    }
    std::array<double, max_epochs> storage;
    const double per_op = scale / static_cast<double>(count) / static_cast<double>(batch);
    std::size_t taken = 0;
    auto measured = [&] {
        reset();
        counted_begin();
        const auto ticks = epoch(fn, count);
        counted_end();
        return net(ticks) * per_op;
    };
    for (; taken < settings.epochs; ++taken)
        storage[taken] = measured();
    if (settings.target_rel_mad > 0.0) {
        // The stop rule, between epochs: never inside one.
        const double budget = static_cast<double>(settings.max_time.count());
        double spent = 0.0;
        for (std::size_t i = 0; i < taken; ++i)
            spent += storage[i] * static_cast<double>(count * batch);
        while (taken < max_epochs && spent < budget &&
               !settled(std::span(storage).first(taken), settings.target_rel_mad)) {
            storage[taken] = measured();
            spent += storage[taken] * static_cast<double>(count * batch);
            ++taken;
        }
    }
    counted_finish();
    return summarize(std::span(storage).first(taken), count, settings.warmup, settings.resamples, count);
}

// Alternate independently calibrated cases to limit drift between measurements.
template <class A, class RA, class B, class RB>
result<pair_sample> run_pair(A &a, RA &reset_a, B &b, RB &reset_b, const adaptive &settings,
                             std::uint64_t batch) noexcept(noexcept(a()) && noexcept(reset_a()) && noexcept(b()) &&
                                                          noexcept(reset_b())) {
    validate(settings, batch)??;
    const double scale = active_clock.ns_per_tick;
    const double target = static_cast<double>(settings.min_time.count()) / scale;
    const auto na = calibrate(a, reset_a, target)??;
    const auto nb = calibrate(b, reset_b, target)??;
    auto one_a = [&] {
        reset_a();
        return net(epoch(a, na)) * (scale / static_cast<double>(na) / static_cast<double>(batch));
    };
    bool counting = false; // the subject's measured epochs only: not warm-up, resets or the baseline
    auto one_b = [&] {
        reset_b();
        if (counting)
            counted_begin();
        const auto ticks = epoch(b, nb);
        if (counting)
            counted_end();
        return net(ticks) * (scale / static_cast<double>(nb) / static_cast<double>(batch));
    };
    for (std::size_t w = 0; w < settings.warmup; ++w) {
        (void)one_a();
        (void)one_b();
    }
    counting = true;
    std::array<double, max_epochs> sa, sb, ratios;
    std::size_t taken = 0;
    double spent = 0.0;
    const double budget = static_cast<double>(settings.max_time.count());
    auto step = [&] {
        // Order alternates every epoch with period 4 (ABBA): adjacent pairs share their slot.
        if ((taken + 1) & 2) {
            sb[taken] = one_b();
            sa[taken] = one_a();
        } else {
            sa[taken] = one_a();
            sb[taken] = one_b();
        }
        spent += (sa[taken] * static_cast<double>(na) + sb[taken] * static_cast<double>(nb)) *
                 static_cast<double>(batch);
        ratios[taken] = sa[taken] > 0.0 ? sb[taken] / sa[taken] : 0.0;
        ++taken;
    };
    while (taken < settings.epochs)
        step();
    if (settings.target_rel_mad > 0.0)
        while (taken < max_epochs && spent < budget &&
               !settled(std::span(ratios).first(taken), settings.target_rel_mad))
            step();
    counted_finish();
    return summarize_pair(std::span(sa).first(taken), std::span(sb).first(taken), na, nb, settings.warmup,
                          settings.resamples);
}
}

export namespace madi::bench {
template <class F> result<sample> measure(F &&fn, fixed settings, std::uint64_t batch = 1) noexcept(noexcept(fn())) {
    if (!settings.iterations)
        return std::unexpected(error::zero_iterations);
    if (!batch)
        return std::unexpected(error::zero_batch);
    const double scale = detail::active_clock.ns_per_tick;
    detail::counted_begin();
    const auto ticks = detail::epoch(fn, settings.iterations);
    detail::counted_end();
    detail::counted_finish();
    const auto elapsed = detail::net(ticks);
    const double per_op = static_cast<double>(elapsed) * scale / static_cast<double>(settings.iterations) /
                          static_cast<double>(batch);
    return detail::summarize(std::span(&per_op, 1), settings.iterations, 0, 0, 0);
}

template <class F>
result<sample> measure(F &&fn, adaptive settings = {}, std::uint64_t batch = 1) noexcept(noexcept(fn())) {
    detail::no_reset none;
    return detail::run_adaptive(fn, none, settings, batch);
}
// before_epoch is untimed, including during calibration.
template <class F, class R>
result<sample> measure(F &&fn, adaptive settings, std::uint64_t batch,
                       R &&before_epoch) noexcept(noexcept(fn()) && noexcept(before_epoch())) {
    return detail::run_adaptive(fn, before_epoch, settings, batch);
}

// Measures `subject` against `baseline` with interleaved epochs; ratio = subject / baseline.
template <class A, class B>
result<pair_sample> measure_pair(A &&baseline, B &&subject, adaptive settings = {},
                                 std::uint64_t batch = 1) noexcept(noexcept(baseline()) && noexcept(subject())) {
    detail::no_reset none_a, none_b;
    return detail::run_pair(baseline, none_a, subject, none_b, settings, batch);
}
template <class A, class RA, class B, class RB>
result<pair_sample> measure_pair(A &&baseline, RA &&reset_baseline, B &&subject, RB &&reset_subject,
                                 adaptive settings, std::uint64_t batch = 1) noexcept(noexcept(baseline()) &&
                                                                                       noexcept(reset_baseline()) &&
                                                                                       noexcept(subject()) &&
                                                                                       noexcept(reset_subject())) {
    return detail::run_pair(baseline, reset_baseline, subject, reset_subject, settings, batch);
}
}
