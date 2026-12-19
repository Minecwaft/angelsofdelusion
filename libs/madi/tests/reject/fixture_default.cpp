// expect-error: a madi fixture must be default-constructible
import madi;
struct Needs { explicit Needs(int) {} };
[[=madi::Suite{"invalid", "fixture"}]] void uses(Needs &) {}
consteval { madi::build_runner(); }
