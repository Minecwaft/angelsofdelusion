// expect-error: rows do not match
import madi.bench;
[[=madi::bench::Benchmark{"invalid", "args"}, =madi::bench::cases{std::array{std::tuple{1, 2}}}]] void wrong(int) {}
consteval { madi::bench::build_runner(); }
