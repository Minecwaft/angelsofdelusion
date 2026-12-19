export module miyako.ecs:trace;
export import std;
export import hoshino;
export import reisa;
export import :core;

export namespace miyako {
using hoshino::level_of;
using hoshino::message;
using hoshino::trace_info;
using hoshino::trace_level;

enum class trace_kind : std::uint8_t {
    transition [[=trace_info{trace_level::trace, "an entity changed AI state"}]],
};

/// One AI decision: `target` moved from `from_state` to `to_state` on `tick` because of `reason`,
/// with the trigger bits it saw and, for utility decisions, the winning score.
/// tick is the simulation tick, 64-bit like reisa's and sunna's.
struct trace_event {
    std::uint64_t tick{};
    trace_kind kind{trace_kind::transition};
    TransitionReason reason{TransitionReason::none};
    reisa::entity target{};
    std::uint32_t from_state{};
    std::uint32_t to_state{};
    std::uint32_t trigger_mask{};
    float score{};
};

using trace_ref = hoshino::trace_ref<trace_event>;

/// Reports one committed transition to `trace` (nothing when it is null).
[[gnu::always_inline]] inline void record_decision_trace(
    trace_ref trace,
    reisa::entity entity,
    std::uint64_t tick,
    std::uint32_t from_state,
    std::uint32_t to_state,
    TransitionReason reason,
    std::uint32_t trigger_mask = 0u,
    float score = 0.0f) noexcept {
    if (trace) [[unlikely]] {
        trace.on_trace(trace_event{tick, trace_kind::transition, reason, entity, from_state, to_state,
                                   trigger_mask, score});
    }
}

}
