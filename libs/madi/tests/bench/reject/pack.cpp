// expect-error: requires one type parameter
import madi.bench;
template<class... T> requires (sizeof...(T) == 1)
[[=madi::bench::Benchmark{"invalid", "pack"}, =madi::bench::types{^^float}]] void wrong() {}
consteval { madi::bench::build_runner(); }
