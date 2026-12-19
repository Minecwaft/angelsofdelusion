// expect-error: two Conditions named Check with different predicates
import std;
import miyako.ecs;

struct Health { float current{}; };

using BadTree = miyako::BehaviorTree<
    miyako::Selector<
        miyako::Sequence<
            miyako::Condition<"Check", [](const Health& h) { return h.current < 10.0f; }>,
            miyako::Action<"A">
        >,
        miyako::Sequence<
            miyako::Condition<"Check", [](const Health& h) { return h.current < 50.0f; }>,
            miyako::Action<"B">
        >
    >
>;

static_assert(miyako::bt_action_count<BadTree>() == 2u);
int main() { return 0; }
