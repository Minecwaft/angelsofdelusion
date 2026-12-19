// expect-error: model state must use table SoA storage
import std;
import reisa;
import miyako.ecs;
using namespace miyako;
struct [[=reisa::aos{}]] Mood { unsigned current_state,next_state,state_ticks,flags; };
using Model=model_components<Mood,TriggerMask,AiTransitionEvent4K>;
using W=reisa::world<reisa::schema<Mood,TriggerMask,AiTransitionEvent4K,tick_dt>>;
using Tree=BehaviorTree<Action<"Idle">>;
namespace compiled {
    miyako::compile_bt<Tree,W,group<Mood,TriggerMask>,ActionBindings<>,Model>!();
}
