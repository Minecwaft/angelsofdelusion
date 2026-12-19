// expect-error: duplicate madi benchmark name
import madi.bench;
[[=madi::bench::Benchmark{"same", "name"}]] void first() {}
[[=madi::bench::Benchmark{"same", "name"}]] void second() {}
consteval { madi::bench::build_runner(); }
