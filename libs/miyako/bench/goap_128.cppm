export module miyako_bench.goap_128;
import miyako_bench.goap_growth;

export namespace miyako::growth::worlds_128 {
using domain = independent<"map", "key", "torch", "rope", "food", "water", "boots">::type;
miyako::compile_goap<domain>!();
static_assert(solve_goap(0, 127).id == GoapDecision::GoalSatisfied);
[[gnu::noinline, gnu::noipa]] unsigned pick_128(unsigned world) noexcept {
    return solve_goap(0, world).id;
}
[[=madi::bench::Benchmark{"scale", "goap_128"}]]
void lookup() noexcept { batch<pick_128, 128>(); }
}
