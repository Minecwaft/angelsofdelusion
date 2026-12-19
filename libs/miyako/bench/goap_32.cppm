export module miyako_bench.goap_32;
import miyako_bench.goap_growth;

export namespace miyako::growth::worlds_32 {
using domain = independent<"map", "key", "torch", "rope", "food">::type;
miyako::compile_goap<domain>!();
static_assert(solve_goap(0, 31).id == GoapDecision::GoalSatisfied);
[[gnu::noinline, gnu::noipa]] unsigned pick_32(unsigned world) noexcept {
    return solve_goap(0, world).id;
}
[[=madi::bench::Benchmark{"scale", "goap_32"}]]
void lookup() noexcept { batch<pick_32, 32>(); }
}
