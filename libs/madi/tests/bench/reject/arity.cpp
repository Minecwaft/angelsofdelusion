// expect-error: requires one type parameter
import madi.bench;
template<class T, class U> [[=madi::bench::Benchmark{"invalid", "arity"}, =madi::bench::types{^^float}]] void wrong() {}
consteval { madi::bench::build_runner(); }
