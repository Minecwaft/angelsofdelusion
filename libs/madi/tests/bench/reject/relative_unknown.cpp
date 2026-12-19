// expect-error: relative names an unknown benchmark: invalid/absent
import madi.bench;
[[=madi::bench::Benchmark{"invalid", "relative"}, =madi::bench::relative{"invalid/absent"}]] void wrong() {}
consteval { madi::bench::build_runner(); }
