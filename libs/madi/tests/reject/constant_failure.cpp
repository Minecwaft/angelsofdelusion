// expect-error: madi constant test invalid/constant failed
import madi;
[[=madi::Suite{"invalid", "constant"}, =madi::constant]] constexpr void wrong() {
    int x = 6;
    madi::EXPECT!(x * 7 == 41);
}
consteval { madi::build_runner(); }
