export module miyako_bench.goap_8;
import miyako_bench.goap_growth;

export namespace miyako::growth::worlds_8 {
using domain = independent<"map", "key", "torch">::type;
miyako::compile_goap<domain>!();
static_assert(solve_goap(0, 7).id == GoapDecision::GoalSatisfied);
[[gnu::noinline, gnu::noipa]] unsigned pick_8(unsigned world) noexcept {
    return solve_goap(0, world).id;
}
[[=madi::bench::Benchmark{"scale", "goap_8"}]]
void lookup() noexcept { batch<pick_8, 8>(); }
}
