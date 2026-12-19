export module reisa_tests.core;
import std;
import madi;
import reisa;

export namespace reisa_tests::core {
[[=madi::Suite{"core", "every error has a label"}, =madi::constant]] constexpr void labels() {
    template for (constexpr auto r : std::define_static_array(std::meta::enumerators_of(^^reisa::error))) {
        madi::EXPECT!(!reisa::error_label([:r:]).empty());
        madi::EXPECT!(reisa::error_label([:r:]) != "unknown reisa error");
    }
}

[[=madi::Suite{"core", "result carries the error"}, =madi::constant]] constexpr void result_error() {
    const reisa::result<int> r = std::unexpected(reisa::error::capacity_exhausted);
    madi::REQUIRE_MATCH!(r, {.error: reisa::error::capacity_exhausted});
}
}
