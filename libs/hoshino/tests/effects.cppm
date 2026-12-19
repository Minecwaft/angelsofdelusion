export module hoshino_tests.effects;
import std;
import hoshino;
import madi;

namespace hoshino_tests::effects {
[[=hoshino::hot]] inline std::uint64_t sum(std::span<const std::uint64_t> v) noexcept {
    std::uint64_t s = 0;
    for (auto x : v)
        s += x;
    return s;
}
[[=hoshino::pure]] inline void step(std::span<std::uint32_t> state, hoshino::rng &r) noexcept {
    for (auto &x : state)
        x ^= r.next_u32();
}
}

export namespace hoshino_tests::effects {
[[=madi::Suite{"effects","scope cleanup and observed expressions run once"}]]
void observations() {
    int n=0;
    {
        defer { ++n; };
        auto c=hoshino::check!(++n == 1);
        madi::EXPECT!(c.ok && c.expr=="++n == 1");
    }
    madi::EXPECT!(n==2);
}
struct base { float f{}; };
struct [[=hoshino::packed{16,4}]] nested : base { std::array<float,3> values{}; };
[[=madi::Suite{"effects","finite validation includes bases and arrays"}]]
void finite_values() {
    nested v{};
    madi::EXPECT!(hoshino::reflection::all_finite(v));
    v.f=std::numeric_limits<float>::infinity();
    madi::EXPECT!(!hoshino::reflection::all_finite(v));
    v.f=1;
    v.values[2]=std::numeric_limits<float>::quiet_NaN();
    madi::EXPECT!(!hoshino::reflection::all_finite(v));
}
[[=madi::Suite{"effects", "hot and pure code compiles and runs"}]] void accepted() {
    std::array<std::uint64_t, 4> v{1, 2, 3, 4};
    madi::EXPECT!(sum(v) == 10);
    std::array<std::uint32_t, 2> state{};
    hoshino::rng r{1};
    step(state, r);
    madi::EXPECT!(state[0] != 0 || state[1] != 0);
}

[[=madi::Suite{"effects", "pure forbids everything hot forbids, and more"}]] void sets() {
    using hoshino::effect_class;
    constexpr auto hot = std::to_underlying(hoshino::hot_effects), pure = std::to_underlying(hoshino::impure_effects);
    static_assert((hot & pure) == hot && pure != hot);
    for (auto c : {effect_class::allocate, effect_class::deallocate, effect_class::io, effect_class::blocking,
                   effect_class::throws, effect_class::unknown})
        madi::EXPECT!((hot & std::to_underlying(c)) != 0);
    for (auto c : {effect_class::static_write, effect_class::nondeterministic})
        madi::EXPECT!((hot & std::to_underlying(c)) == 0 && (pure & std::to_underlying(c)) != 0);
}
}
