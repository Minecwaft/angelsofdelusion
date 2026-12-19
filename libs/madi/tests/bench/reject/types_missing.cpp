// expect-error: requires one type parameter and a madi::bench::types annotation
import madi.bench;
template<class T> [[=madi::bench::Benchmark{"invalid", "untyped"}]] void wrong() {}
consteval { madi::bench::build_runner(); }
