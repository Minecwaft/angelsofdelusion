// expect-error: requires a non-deleted void()
import madi.bench;
template<class T> [[=madi::bench::Benchmark{"invalid", "template"}, =madi::bench::types{^^float}]] T wrong(T input) { return input; }
consteval { madi::bench::build_runner(); }
