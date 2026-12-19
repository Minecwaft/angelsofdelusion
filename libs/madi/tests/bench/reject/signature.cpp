// expect-error: requires a non-deleted void()
import madi.bench;
[[=madi::bench::Benchmark{"bad", "type"}]] int wrong(int n) { return n; }
consteval { madi::bench::build_runner(); }
