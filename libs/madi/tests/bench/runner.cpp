import madi.bench;
import sample_cases;
static_assert(noexcept(example::typed<float>()) && !noexcept(example::typed<double>()));
[[=madi::bench::Benchmark{"local", "plain"}]] void local_case() {
    unsigned n = 42;
    madi::bench::clobber!();
    madi::bench::do_not_optimize!(n);
}
int echo_count(int argc, char **) { return argc; }
int answer() { return 42; }
consteval {
    madi::bench::build_runner({.commands = {{"--echo-count", ^^echo_count}, {"--answer", ^^answer}}});
}
