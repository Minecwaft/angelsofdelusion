// expect-error: unsupported multi-action execution
import std;
import miyako.ecs;

using Tree = miyako::BehaviorTree<miyako::Parallel<miyako::ParallelPolicy::require_all, miyako::Action<"A">, miyako::Action<"B">>>;
static_assert(miyako::bt_action_count<Tree>() > 0);
