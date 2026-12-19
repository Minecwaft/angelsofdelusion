// expect-error: a fixture reference or args parameters
import madi.bench;
struct state {};
[[=madi::bench::Benchmark{"invalid", "fixture"}]] void wrong(const state &) {}
consteval { madi::bench::build_runner(); }
