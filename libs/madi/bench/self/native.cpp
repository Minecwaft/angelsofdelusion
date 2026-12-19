import std;
import madi.bench;
import madi_bench_self.work;

namespace bench {
struct native_harness {
    std::uint64_t iterations, batch;
    template <class Work> double run(Work &fn) {
        auto r = madi::bench::measure(fn, madi::bench::fixed(iterations), batch);
        return r ? r->ns_per_op : -1.0;
    }
};
std::optional<observation> native(std::string_view name, u64 seed) { return dispatch<native_harness>(name, seed); }
}
