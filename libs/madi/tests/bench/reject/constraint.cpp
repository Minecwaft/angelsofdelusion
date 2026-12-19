// expect-error: cannot be instantiated with
import madi.bench;
template<std::integral T> [[=madi::bench::Benchmark{"invalid", "constraints"}, =madi::bench::types{^^float}]] void integers() {}
consteval { madi::bench::build_runner(); }
