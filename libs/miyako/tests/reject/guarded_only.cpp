// expect-error: end the tree with an unconditional fallback action
import std;
import reisa;
import miyako.ecs;
using namespace miyako;
struct [[=reisa::resource{}]] Rules { unsigned enabled; };
using W=reisa::world<reisa::schema<AiState,TriggerMask,Rules,AiTransitionEvent4K,tick_dt>>;
using Tree=BehaviorTree<Sequence<Condition<"Active",[](const Rules& r){return r.enabled!=0;}>,
    Action<"Look">>>;
namespace compiled {
    miyako::compile_bt<Tree,W,group<AiState,TriggerMask>,ActionBindings<>,AiTransitionEvent4K>!();
}
