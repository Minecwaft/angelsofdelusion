// expect-error: component is not in this world's schema
import std;
import reisa;
import miyako.ecs;
using namespace miyako;
struct [[=reisa::resource{}]] Rules { unsigned enabled; };
using W=reisa::world<reisa::schema<AiState,TriggerMask,AiTransitionEvent4K,tick_dt>>;
using Tree=BehaviorTree<Selector<Sequence<Condition<"Active",[](const Rules& r){return r.enabled!=0;}>,
    Action<"Look">>,Action<"Rest">>>;
namespace compiled {
    miyako::compile_bt<Tree,W,group<AiState,TriggerMask>,ActionBindings<>,AiTransitionEvent4K>!();
}
