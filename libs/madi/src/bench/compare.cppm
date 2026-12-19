export module madi.bench:compare;
import std;

export namespace madi::bench::compare {
constexpr bool valid_time(double time) noexcept { return time > 0.0 && __builtin_isfinite(time); }

struct time_change {
    double ratio;

    constexpr bool valid() const noexcept {
        return valid_time(ratio) && valid_time(rate()) && __builtin_isfinite(percent());
    }
    constexpr double percent() const noexcept { return 100.0 * (ratio - 1.0); }
    constexpr double rate() const noexcept { return 1.0 / ratio; }
    constexpr const char *direction() const noexcept { return ratio < 1.0 ? "less" : "more"; }
    constexpr bool unchanged() const noexcept { return percent() > -0.05 && percent() < 0.05; }
};

constexpr bool includes_no_change(double low, double high) noexcept { return low <= 1.0 && high >= 1.0; }

static_assert(time_change{75.0 / 100.0}.percent() == -25.0);
static_assert(time_change{75.0 / 100.0}.rate() == 100.0 / 75.0);
static_assert(time_change{125.0 / 100.0}.percent() == 25.0);
static_assert(time_change{125.0 / 100.0}.rate() == 0.8);
static_assert(!time_change{0.0}.valid() && !time_change{-1.0}.valid());
static_assert(includes_no_change(0.96, 1.04) && !includes_no_change(0.75, 0.95));
}
