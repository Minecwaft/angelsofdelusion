// expect-error: binds its own group, so it needs a state tag in that group
import std;
import reisa;
import miyako.ecs;
struct Stats { float hp; };
struct Logic { float x; };
void run(Logic &l, float dt) { l.x += dt; }
using Tree = miyako::BehaviorTree<miyako::Selector<miyako::Action<"Run">>>;
using Group = miyako::group<miyako::AiState, miyako::TriggerMask, Stats>;
using Bindings = miyako::ActionBindings<miyako::BindAction<"Run", miyako::group<Logic>, run>>;
using World = reisa::world<reisa::schema<miyako::AiState, miyako::TriggerMask, Stats, Logic, miyako::AiTransitionEvent4K,
                                         miyako::tick_dt>>;
namespace compiled {
    miyako::compile_bt<Tree, World, Group, Bindings, miyako::AiTransitionEvent4K, void>!();
}
