// expect-error: hoshino::forbid: wrong may perform a forbidden effect: allocate
import madi.bench;
[[=madi::bench::Benchmark{"invalid", "allocates"}, =madi::bench::forbid{madi::bench::allocate}]] void wrong() {
    auto *p = new int(1);
    madi::bench::do_not_optimize!(*p);
    delete p;
}
consteval { madi::bench::build_runner(); }
