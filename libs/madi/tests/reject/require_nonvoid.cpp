// expect-error: return-statement with no value
// REQUIRE! leaves the enclosing function with `return;`, so it is ill-formed outside void().
import madi;
int helper() { madi::REQUIRE!(1 + 1 == 2); return 1; }
[[=madi::Suite{"invalid", "require"}]] void uses() { (void)helper(); }
consteval { madi::build_runner(); }
