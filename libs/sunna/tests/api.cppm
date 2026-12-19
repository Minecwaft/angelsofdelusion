export module sunna_tests.api;
import std;
import madi;
import sunna;

export namespace sunna_tests::api {
[[=madi::Suite{"api", "every error has a message"}, =madi::constant]] constexpr void messages() {
    template for (constexpr auto r : std::define_static_array(std::meta::enumerators_of(^^sunna::error))) {
        madi::EXPECT!(!sunna::message([:r:]).empty());
        madi::EXPECT!(sunna::message([:r:]) != "unknown sunna error");
    }
}

[[=madi::Suite{"api", "fill_random"}]] void random() {
    std::array<std::byte, 32> a{}, b{};
    madi::REQUIRE_MATCH!(sunna::fill_random(a), {.value});
    madi::REQUIRE_MATCH!(sunna::fill_random(b), {.value});
    madi::EXPECT!(a != b);
}

[[=madi::Suite{"api", "clock is monotonic"}]] void clock() {
    const auto a = sunna::now();
    const auto b = sunna::now();
    madi::EXPECT!(b >= a);
}
}
