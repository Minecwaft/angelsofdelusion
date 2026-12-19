// expect-error: unreachable action Never at flattened index 1
import std;
import reisa;
import miyako.ecs;
struct Bad { float rep_0; };
using Tree = miyako::BehaviorTree<miyako::Selector<miyako::Action<"First">, miyako::Action<"Never">>>;
using Group = miyako::group<miyako::AiState, miyako::TriggerMask, Bad>;
using World = reisa::world<reisa::schema<miyako::AiState, miyako::TriggerMask, Bad, miyako::AiTransitionEvent4K>>;
namespace compiled {
    miyako::compile_bt<Tree, World, Group, miyako::ActionBindings<>, miyako::AiTransitionEvent4K, void>!();
}
