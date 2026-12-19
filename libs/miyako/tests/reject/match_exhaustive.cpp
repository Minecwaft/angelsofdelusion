// expect-error: match is not exhaustive
enum class EnemyState { patrol, attack, flee };

constexpr EnemyState next_state(EnemyState s) {
    // Deliberately omits EnemyState::flee without a wildcard so C++29 match fails to compile.
    return match (s) -> EnemyState {
        case EnemyState::patrol => EnemyState::attack;
        case EnemyState::attack => EnemyState::patrol;
    };
}

int main() { return static_cast<int>(next_state(EnemyState::patrol)); }
