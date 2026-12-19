// expect-error: resources must be read by const reference
import std;
import reisa;
import miyako.ecs;
using namespace miyako;
struct [[=reisa::resource{}]] Rules { unsigned enabled; };
using W=reisa::world<reisa::schema<AiState,TriggerMask,Rules,AiTransitionEvent4K,tick_dt>>;
using Tree=BehaviorTree<Selector<Sequence<Condition<"Active",[](Rules& r){return r.enabled!=0;}>,
    Action<"Look">>,Action<"Rest">>>;
namespace compiled {
    miyako::compile_bt<Tree,W,group<AiState,TriggerMask>,ActionBindings<>,AiTransitionEvent4K>!();
}
