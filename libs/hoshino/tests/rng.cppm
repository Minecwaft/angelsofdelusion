export module hoshino_tests.rng;
import std;
import hoshino;
import madi;

export namespace hoshino_tests::rng {
[[=madi::Suite{"rng", "SplitMix64 reference values, at run time and compile time"}]] void reference() {
    // The first outputs of SplitMix64 seeded with 1234567 (Vigna's reference implementation).
    hoshino::rng r{1234567};
    madi::EXPECT!(r.next() == 6457827717110365317ull);
    madi::EXPECT!(r.next() == 3203168211198807973ull);
    madi::EXPECT!(r.next() == 9817491932198370423ull);
    constexpr auto first = [] { hoshino::rng c{1234567}; return c.next(); }();
    static_assert(first == 6457827717110365317ull);
}

[[=madi::Suite{"rng", "below, next_u32 and unit_f32 stay in range"}]] void ranges() {
    hoshino::rng r{42};
    bool ok = true;
    std::array<std::uint32_t, 7> hits{};
    for (int i = 0; i < 70000; ++i) {
        const auto b = r.below(7);
        ok = ok && b < 7;
        if (b < 7)
            ++hits[b];
        const float f = r.unit_f32();
        ok = ok && f >= 0.0f && f < 1.0f;
    }
    madi::EXPECT!(ok);
    madi::EXPECT!(r.below(0) == 0);
    bool spread = true;
    for (auto h : hits)
        spread = spread && h > 9000 && h < 11000;
    madi::EXPECT!(spread);
    hoshino::rng a{5}, b{5};
    madi::EXPECT!(a.next_u32() == static_cast<std::uint32_t>(b.next() >> 32));
}
}
