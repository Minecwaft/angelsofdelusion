// expect-error: resources are system inputs, not entity group members
import std;
import reisa;
import miyako.ecs;
using namespace miyako;
struct [[=reisa::resource{}]] Rules { unsigned enabled; };
using W=reisa::world<reisa::schema<AiState,TriggerMask,Rules,AiTransitionEvent4K,tick_dt>>;
using Tree=BehaviorTree<Selector<Sequence<Condition<"Active",[](const Rules& r){return r.enabled!=0;}>,
    Action<"Look">>,Action<"Rest">>>;
namespace compiled {
    miyako::compile_bt<Tree,W,group<AiState,TriggerMask,Rules>,ActionBindings<>,AiTransitionEvent4K>!();
}
