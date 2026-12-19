export module miyako.ecs:core;
export import std;
export import hoshino;
export import reisa;

export namespace miyako {

template <std::size_t N> using FixedString = hoshino::fixed_string<N>;

/// Execution result returned by Behavior Tree leaf actions.
enum class Status : std::uint8_t {
    running = 0,
    success = 1,
    failure = 2,
};

/// Reason tag recorded when an entity transitions between AI states.
enum class TransitionReason : std::uint32_t {
    none = 0,
    condition = 1,
    utility = 2,
    bt_success = 3,
    bt_failure = 4,
    bt_preempt = 5,
    external = 6,
    goap = 7,
};

constexpr std::string_view reason_label(TransitionReason r) noexcept {
    return hoshino::reflection::enum_name(r);
}

/// Core 16-byte zero-padding state component. soa: the bulk kernels load current_state and
/// next_state as contiguous columns.
struct [[=reisa::soa{}]] [[=hoshino::packed{16, 4}]] AiState {
    std::uint32_t current_state{};
    std::uint32_t next_state{};
    std::uint32_t state_ticks{};
    std::uint32_t flags{};
};
static_assert(sizeof(AiState) == 16);
static_assert(std::is_trivially_copyable_v<AiState>);

/// Pre-evaluated 32-bit condition bitmask populated by Phase 1 AVX-512 perception passes.
struct [[=reisa::soa{}]] [[=hoshino::packed{4, 4}]] TriggerMask {
    std::uint32_t bits{};
};
static_assert(sizeof(TriggerMask) == 4);
static_assert(std::is_trivially_copyable_v<TriggerMask>);

/// Last Utility AI scoring result stored as an 8-byte zero-padding SoA component.
struct [[=reisa::soa{}]] [[=hoshino::packed{8, 4}]] AiUtilityScore {
    float last_best_score{};
    std::uint32_t last_winner{};
};
static_assert(sizeof(AiUtilityScore) == 8);
static_assert(std::is_trivially_copyable_v<AiUtilityScore>);

/// Rollback-deterministic PRNG component: hoshino::rng (splitmix64) stored per entity, so world
/// snapshots, rollbacks and state hashes cover AI randomness automatically.
struct AiRng {
    hoshino::rng rng{0x9E3779B97F4A7C15ULL};

    constexpr std::uint64_t next_u64() noexcept { return rng.next(); }
    constexpr std::uint32_t next_u32() noexcept { return rng.next_u32(); }
    /// Uniform in [0, 1) with a 24-bit mantissa.
    constexpr float next_unit_f32() noexcept { return rng.unit_f32(); }
};
static_assert(sizeof(AiRng) == 8);
static_assert(std::is_trivially_copyable_v<AiRng>);

/// The dense queue is a fast path. reisa indexes excess decisions by entity slot
/// and merges them with the sorted prefix in the same tick.
struct [[=reisa::event{65536}]] AiTransitionEvent {
    using indexed_targets = void;
    reisa::entity target{};
};
static_assert(sizeof(AiTransitionEvent) == 8);

/// Compact transition queue (4,096 events) for smaller worlds.
struct [[=reisa::event{4096}]] AiTransitionEvent4K {
    using indexed_targets = void;
    reisa::entity target{};
};

/// Large transition queue (262,144 events) for large-scale benchmarks.
struct [[=reisa::event{262144}]] AiTransitionEvent256K {
    using indexed_targets = void;
    reisa::entity target{};
};

// Supply this policy in the queue position for independent models.
template<class State, class Triggers, class Events, class Score=AiUtilityScore>
struct model_components {
    using state=State;
    using triggers=Triggers;
    using events=Events;
    using score=Score;
    static_assert(requires(State s) {
        {s.current_state} -> std::same_as<std::uint32_t&>;
        {s.next_state} -> std::same_as<std::uint32_t&>;
        {s.state_ticks} -> std::same_as<std::uint32_t&>;
    }, "miyako: model state requires writable uint32 fields");
};
template<class Q> struct model_traits : model_components<AiState,TriggerMask,Q> {};
template<class... C> struct model_traits<model_components<C...>> : model_components<C...> {};

/// Macro synthesizing a custom-capacity transition queue struct.
__macro define_transition_queue(std::meta::token_sequence name, std::size_t capacity) {
    const auto cap_tok = std::meta::reflect_constant(capacity);
    return ^^{
        struct [[=::reisa::event{$cap_tok}]] $name {
            using indexed_targets = void;
            ::reisa::entity target{};
        };
    };
}

/// The length of one simulation tick, a world resource read by the generated schedule systems
/// (a reisa system can take resources, not loose arguments). Add it to the schema of any world
/// that runs a model's Schedule, and set it from the title's constexpr tick rate.
struct [[=reisa::resource{}]] tick_dt {
    float seconds{1.0f / 60.0f};
};

/// The components that select a model's entities: miyako::group<AiState, Perception, Health>.
/// Empty types (tags) only filter; the others are read or written as the model's callables need.
template <class... Ts>
struct group {};


template <class T>
concept ZeroPaddingComponent =
    std::is_trivially_copyable_v<T> &&
    hoshino::reflection::padding_free(^^T, hoshino::reflection::layout::component);

}
