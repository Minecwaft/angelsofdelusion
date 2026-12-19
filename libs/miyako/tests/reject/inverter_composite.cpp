// expect-error: miyako::Inverter wraps a Condition
import std;
import reisa;
import miyako.ecs;
struct Stats { float hp; };
using Tree = miyako::BehaviorTree<miyako::Selector<
    miyako::Sequence<miyako::Inverter<miyako::Sequence<miyako::Condition<"Low", [](const Stats &s) { return s.hp < 1.0f; }>,
                                                        miyako::Action<"Heal">>>>,
    miyako::Action<"Idle">>>;
using Group = miyako::group<miyako::AiState, miyako::TriggerMask, Stats>;
using World = reisa::world<reisa::schema<miyako::AiState, miyako::TriggerMask, Stats, miyako::AiTransitionEvent4K>>;
namespace compiled {
    miyako::compile_bt<Tree, World, Group, miyako::ActionBindings<>, miyako::AiTransitionEvent4K, void>!();
}
