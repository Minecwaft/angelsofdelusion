// expect-error: unsupported multi-action execution
import std;
import miyako.ecs;

using Tree = miyako::BehaviorTree<miyako::Selector<miyako::Parallel<miyako::ParallelPolicy::require_one, miyako::Action<"A">, miyako::Action<"B">>, miyako::Action<"Fallback">>>;
static_assert(miyako::bt_action_count<Tree>() > 0);
