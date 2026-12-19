// expect-error: undefined target state
import std;
import miyako.ecs;

struct Perception { float distance{}; };

using BadFsm = miyako::StateMachine<
    miyako::State<"Patrol",
        miyako::Transition<"Atack", [](const Perception& p) { return p.distance < 5.0f; }>
    >,
    miyako::State<"Attack", miyako::Terminal>
>;

static_assert(miyako::validate_fsm<BadFsm>());
int main() { return 0; }
