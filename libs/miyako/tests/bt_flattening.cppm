export module miyako_tests.bt_flattening;
import std;
import reisa;
import hoshino;
import miyako.ecs;
import madi.bench;
import madi;

export namespace miyako::tests {

[[=madi::Suite{"bt", "3-phase flattened BT, TriggerMask, sorted commit, and parallel Schedule"}]]
void bt_three_phase_and_schedule();

[[=madi::Suite{"bt", "avx512 SimdCmp decide_avx512 matches match matrix across tail lanes"}]]
void bt_simd_decide_and_partition();

[[=madi::Suite{"bt", "define_aggregate AiMemory tracks Repeat, MemorySequence, and Cooldown"}]]
void bt_stateful_ai_memory_progression();

}

module :private;

namespace miyako::tests::bt {

struct [[=reisa::soa{}]] Health {
    float current{100.0f};
    float max{100.0f};
};

struct [[=reisa::soa{}]] Perception {
    float distance{10.0f};
    float aggro{0.0f};
};

struct Transform {
    float x{};
    float y{};
};

struct FleeTag {};
struct FleeLogic {
    float dx{1.0f};
    float speed{5.0f};
};

struct AttackTag {};
struct AttackLogic {
    float damage{10.0f};
    float hits{0.0f};
};

struct WanderTag {};
struct WanderLogic {
    float vx{2.0f};
    float progress{0.0f};
};

struct count_sink {
    std::uint32_t n = 0;
    void on_trace(const miyako::trace_event&) noexcept { ++n; }
};

// 1. Exact declarative BehaviorTree with lambda Conditions and symbolic Action leaves.
using MonsterBrain = miyako::BehaviorTree<
    miyako::Selector<
        miyako::Sequence<
            miyako::Condition<"IsDying", [](const Health& h) { return h.current < 10.0f; }>,
            miyako::Action<"Flee">
        >,
        miyako::Sequence<
            miyako::Condition<"InMelee", [](const Perception& p) { return p.distance < 2.5f; }>,
            miyako::Action<"MeleeStrike">
        >,
        miyako::Action<"Wander">
    >
>;

struct MonsterMemory;
consteval { miyako::define_ai_memory<MonsterBrain>(^^MonsterMemory); }
static_assert(std::is_empty_v<MonsterMemory>);
static_assert(miyako::ZeroPaddingComponent<MonsterMemory>);
namespace layout_checks {
struct tag {};
struct numeric { unsigned a, b; };
struct derived : tag { unsigned value; };
struct indirect { int *address; };
union overlay { float f; unsigned i; };
static_assert(miyako::ZeroPaddingComponent<tag> && miyako::ZeroPaddingComponent<numeric>);
static_assert(!miyako::ZeroPaddingComponent<derived> && !miyako::ZeroPaddingComponent<indirect>);
static_assert(!miyako::ZeroPaddingComponent<overlay>);
}

static_assert(miyako::bt_action_count<MonsterBrain>() == 3u);
static_assert(miyako::bt_condition_count<MonsterBrain>() == 2u);
static_assert(miyako::bt_memory_tracker_count<MonsterBrain>() == 0u);
static_assert(miyako::bt_is_pure_reactive<MonsterBrain>());
static_assert(miyako::all_bt_states_reachable<MonsterBrain>());
static_assert(miyako::bt_state_id_of<MonsterBrain, "Flee">() == 0u);
static_assert(miyako::bt_state_id_of<MonsterBrain, "MeleeStrike">() == 1u);
static_assert(miyako::bt_state_id_of<MonsterBrain, "Wander">() == 2u);

using GuardChains = miyako::BehaviorTree<miyako::Selector<
    miyako::Sequence<miyako::Inverter<miyako::Inverter<miyako::Condition<"LowHp", [](const Health &h) { return h.current < 25.0f; }>>>, miyako::Action<"Even">>,
    miyako::MemorySequence<miyako::Inverter<miyako::Inverter<miyako::Inverter<miyako::Condition<"Near", [](const Perception &p) { return p.distance < 2.0f; }>>>>,
                           miyako::Action<"Odd">>,
    miyako::Action<"Rest">>>;
static_assert(miyako::bt_guard_of<GuardChains, "Even">().pos == miyako::bt_trigger_bit_of<GuardChains, "LowHp">() &&
              miyako::bt_guard_of<GuardChains, "Even">().neg == 0u);
static_assert(miyako::bt_guard_of<GuardChains, "Odd">().neg == miyako::bt_trigger_bit_of<GuardChains, "Near">() &&
              miyako::bt_guard_of<GuardChains, "Odd">().pos == 0u);

void flee_step(FleeLogic& logic, float dt) {
    logic.dx += logic.speed * dt;
}

void melee_step(AttackLogic& logic, float dt) {
    logic.hits += 1.0f + dt * 0.0f;
}

void wander_step(WanderLogic& logic, float dt) {
    logic.progress += logic.vx * dt;
}

using MonsterGroup = miyako::group<
    miyako::AiState, miyako::TriggerMask, Health, Perception, Transform, MonsterMemory>;
using FleeGroup   = miyako::group<FleeTag, FleeLogic>;
using AttackGroup = miyako::group<AttackTag, AttackLogic>;
using WanderGroup = miyako::group<WanderTag, WanderLogic>;

using MonsterBindings = miyako::ActionBindings<
    miyako::BindAction<"Flee",        FleeGroup,   flee_step,   FleeTag>,
    miyako::BindAction<"MeleeStrike", AttackGroup, melee_step,  AttackTag>,
    miyako::BindAction<"Wander",      WanderGroup, wander_step, WanderTag>
>;

using MonsterWorld = reisa::world<reisa::schema<
    reisa::capacity<256>, miyako::AiState, miyako::TriggerMask, Health, Perception, Transform, MonsterMemory,
    FleeTag, FleeLogic, AttackTag, AttackLogic, WanderTag, WanderLogic, miyako::AiTransitionEvent4K,
    miyako::tick_dt>>;

namespace compiled_monster {
    miyako::compile_bt<
        MonsterBrain,
        MonsterWorld,
        MonsterGroup,
        MonsterBindings,
        miyako::AiTransitionEvent4K,
        MonsterMemory
    >!();
}

static_assert(compiled_monster::Schedule::wave_count == 1u);

using SimdBrain = miyako::BehaviorTree<
    miyako::Selector<
        miyako::Sequence<
            miyako::Condition<"IsDying", miyako::lt<&Health::current, 10.0f>>,
            miyako::Action<"Flee", [](Transform& t, float dt) { t.x -= 4.0f * dt; }>
        >,
        miyako::Sequence<
            miyako::Condition<"InMelee", miyako::lt<&Perception::distance, 2.5f>>,
            miyako::Action<"MeleeStrike", [](Transform& t, float dt) { t.y += 2.0f * dt; }>
        >,
        miyako::Action<"Wander", [](Transform& t, float dt) { t.x += 1.0f * dt; }>
    >
>;

using SimdGroup = miyako::group<miyako::AiState, miyako::TriggerMask, Health, Perception, Transform>;
using SimdWorld = reisa::world<reisa::schema<reisa::capacity<256>, miyako::AiState, miyako::TriggerMask, Health,
                                             Perception, Transform, miyako::AiTransitionEvent4K, miyako::tick_dt>>;

namespace compiled_simd {
    miyako::compile_bt<SimdBrain, SimdWorld, SimdGroup, miyako::ActionBindings<>, miyako::AiTransitionEvent4K>!();
}

inline miyako::Status charge_fn(Transform& t, float dt) {
    t.x = std::fma(3.0f,dt,t.x);
    return miyako::Status::success;
}

inline miyako::Status strike_fn(Transform& t, float dt) {
    t.y = std::fma(5.0f,dt,t.y);
    return miyako::Status::success;
}

inline miyako::Status idle_fn(Transform& t, float dt) {
    t.x = std::fma(0.1f,dt,t.x);
    return miyako::Status::running;
}

using Guarded=miyako::BehaviorTree<miyako::Selector<
    miyako::MemorySequence<miyako::Condition<"Ready",[](const Health& h){return h.current>0;}>,
        miyako::Selector<miyako::Sequence<miyako::Condition<"High",[](const Health& h){return h.current>50;}>,
            miyako::Action<"Charge",charge_fn>>,miyako::Action<"Slow",idle_fn>>,
        miyako::Action<"Strike",strike_fn>>,miyako::Action<"Idle",idle_fn>>>;
struct Progress;
consteval { miyako::define_ai_memory<Guarded>(^^Progress); }
using Squad=miyako::group<miyako::AiState,miyako::TriggerMask,Transform,Health,Progress>;
using Party=reisa::world<reisa::schema<reisa::capacity<4>,miyako::AiState,miyako::TriggerMask,Transform,Health,
    Progress,miyako::AiTransitionEvent4K,miyako::tick_dt>>;
namespace guarded {
    miyako::compile_bt<Guarded,Party,Squad,miyako::ActionBindings<>,miyako::AiTransitionEvent4K,Progress>!();
}

using StatefulBrain = miyako::BehaviorTree<
    miyako::Selector<
        miyako::Cooldown<3u,
            miyako::MemorySequence<
                miyako::Repeat<2u, miyako::Action<"Charge", charge_fn>>,
                miyako::Action<"Strike", strike_fn>
            >
        >,
        miyako::Action<"Idle", idle_fn>
    >
>;

struct StatefulMemory;
consteval { miyako::define_ai_memory<StatefulBrain>(^^StatefulMemory, false); }
static_assert(sizeof(StatefulMemory) == 12u); // cd_0, seq_1, rep_2 -> exact 3x uint32_t, 0 padding!
static_assert(miyako::ZeroPaddingComponent<StatefulMemory>);
static_assert(!miyako::bt_is_pure_reactive<StatefulBrain>());
static_assert(miyako::bt_memory_tracker_count<StatefulBrain>() == 3u);

struct StatefulMemoryAligned64;
consteval { miyako::define_ai_memory<StatefulBrain>(^^StatefulMemoryAligned64, true); }
static_assert(alignof(StatefulMemoryAligned64) == 64u);
static_assert(sizeof(StatefulMemoryAligned64) == 64u);
static_assert(miyako::ZeroPaddingComponent<StatefulMemoryAligned64>);

using StatefulGroup = miyako::group<miyako::AiState, miyako::TriggerMask, Transform, StatefulMemory>;
using StatefulWorld = reisa::world<reisa::schema<reisa::capacity<64>, miyako::AiState, miyako::TriggerMask, Transform,
                                                 StatefulMemory, miyako::AiTransitionEvent4K, miyako::tick_dt>>;

namespace dedicated_stateful {
    using Actions = miyako::ActionBindings<miyako::BindAction<"Charge", miyako::group<Transform>, charge_fn>,
                                           miyako::BindAction<"Strike", miyako::group<Transform>, strike_fn>>;
    miyako::compile_bt<StatefulBrain, StatefulWorld, StatefulGroup, Actions,
                       miyako::AiTransitionEvent4K, StatefulMemory>!();
}
static_assert(miyako::all_bt_states_reachable<StatefulBrain>());
using Shadowed = miyako::BehaviorTree<miyako::Selector<miyako::Action<"First">, miyako::Action<"Never">>>;
static_assert(!miyako::all_bt_states_reachable<Shadowed>());

namespace compiled_stateful {
    miyako::compile_bt<
        StatefulBrain, StatefulWorld, StatefulGroup,
        miyako::ActionBindings<>, miyako::AiTransitionEvent4K, StatefulMemory
    >!();
}

template <class World>
std::uint32_t state_of(World& w, reisa::entity e) {
    return w.template get<miyako::AiState>(e)->current_state;
}

}

namespace miyako::tests {

void bt_three_phase_and_schedule() {
    using namespace bt;
    auto w = std::move(*MonsterWorld::open({}));
    std::vector<reisa::entity> ents;
    ents.reserve(48);
    for (std::uint32_t i = 0; i < 48; ++i) {
        const float hp = (i % 3u == 0u) ? 5.0f : 80.0f;
        const float dist = (i % 3u == 1u) ? 1.5f : 12.0f;
        const auto e = w.spawn(
            miyako::AiState{miyako::bt_state_id_of<MonsterBrain, "Wander">(), 0u, 0u, 0u},
            miyako::TriggerMask{}, Health{hp, 100.0f}, Perception{dist, 0.0f}, Transform{}, MonsterMemory{},
            FleeLogic{}, AttackLogic{}, WanderLogic{}, WanderTag{});
        madi::REQUIRE!(e.has_value());
        ents.push_back(*e);
    }

    count_sink sink;
    const auto trace = miyako::trace_ref::bind(sink);
    w.resource<miyako::tick_dt>().seconds = 1.0f / 60.0f;
    auto ex = std::move(*hoshino::executor::open({.workers = 2}));
    auto cmds = std::move(*reisa::command_set<MonsterWorld>::open({.workers = compiled_monster::Schedule::widest}));
    auto tick = [&](std::uint32_t t) {
        compiled_monster::eval_conditions(w);
        compiled_monster::eval_transitions(w);
        madi::REQUIRE!(compiled_monster::commit_transitions(w, t, trace).has_value());
        (void)compiled_monster::Schedule::run(w, *ex, cmds);
    };
    tick(0); // the first commit commits the event sort scratch
    const auto measured = madi::bench::count([&] {
        for (std::uint32_t t = 1; t < 60; ++t) tick(t);
    });
    madi::REQUIRE!(measured.has_value());
    madi::EXPECT!(measured->allocations == 0u);

    // Entities % 3 == 0 should be Flee, % 3 == 1 should be MeleeStrike, % 3 == 2 should remain Wander.
    madi::EXPECT!((w.query<reisa::with<FleeTag>, reisa::read<FleeLogic>>().count() == 16u));
    madi::EXPECT!((w.query<reisa::with<AttackTag>, reisa::read<AttackLogic>>().count() == 16u));
    madi::EXPECT!((w.query<reisa::with<WanderTag>, reisa::read<WanderLogic>>().count() == 16u));
    madi::EXPECT!(state_of(w, ents[0]) == miyako::bt_state_id_of<MonsterBrain, "Flee">());
    madi::EXPECT!(state_of(w, ents[1]) == miyako::bt_state_id_of<MonsterBrain, "MeleeStrike">());
    madi::EXPECT!(state_of(w, ents[2]) == miyako::bt_state_id_of<MonsterBrain, "Wander">());

    for (auto e : ents) madi::EXPECT!(w.get<miyako::AiState>(e)->state_ticks == 60u);

    madi::EXPECT!(w.get<FleeLogic>(ents[0])->dx > 5.9f);
    madi::EXPECT!(w.get<AttackLogic>(ents[1])->hits == 60.0f);
    madi::EXPECT!(w.get<WanderLogic>(ents[2])->progress > 1.9f);
    madi::EXPECT!(sink.n == 32u); // 16 Flee + 16 Attack migrated on tick 0.
}

void bt_simd_decide_and_partition() {
    using namespace bt;
    constexpr std::uint32_t N = 12293u; // 40% change, over 4K, with a scalar tail.
    auto wa = std::move(*SimdWorld::open({.capacity = N}));
    auto wb = std::move(*SimdWorld::open({.capacity = N}));
    auto wc = std::move(*SimdWorld::open({.capacity = N}));
    std::vector<reisa::entity> ea, eb, ec;
    for (std::uint32_t i = 0; i < N; ++i) {
        const float hp = (i % 5u == 0u) ? 4.0f : 50.0f;
        const float dist = (i % 4u == 0u) ? 1.0f : 8.0f;
        const miyako::AiState init{miyako::bt_state_id_of<SimdBrain, "Wander">()};
        ea.push_back(*wa.spawn(init, miyako::TriggerMask{}, Health{hp, 100.0f}, Perception{dist, 0.0f}, Transform{}));
        eb.push_back(*wb.spawn(init, miyako::TriggerMask{}, Health{hp, 100.0f}, Perception{dist, 0.0f}, Transform{}));
        ec.push_back(*wc.spawn(init, miyako::TriggerMask{}, Health{hp, 100.0f}, Perception{dist, 0.0f}, Transform{}));
    }

    compiled_simd::eval_conditions(wa);
    compiled_simd::eval_transitions(wa);
    madi::REQUIRE!(compiled_simd::commit_transitions(wa).has_value());

    compiled_simd::decide_avx512(wb);
    madi::REQUIRE!(compiled_simd::commit_transitions(wb).has_value());

    compiled_simd::eval_conditions(wc);
    compiled_simd::eval_transitions_avx512(wc);
    madi::REQUIRE!(compiled_simd::commit_transitions(wc).has_value());

    std::uint32_t changed = 0;
    for (std::uint32_t i = 0; i < N; ++i) {
        madi::EXPECT!(state_of(wa, ea[i]) == state_of(wb, eb[i]));
        madi::EXPECT!(state_of(wa, ea[i]) == state_of(wc, ec[i]));
        changed += state_of(wa, ea[i]) != miyako::bt_state_id_of<SimdBrain, "Wander">();
    }
    madi::EXPECT!(changed > 4096u);
    madi::EXPECT!(wa.events<AiTransitionEvent4K>().dropped() == 0u);
    madi::EXPECT!(wb.events<AiTransitionEvent4K>().dropped() == 0u);
    madi::EXPECT!(wc.events<AiTransitionEvent4K>().dropped() == 0u);

    auto part = std::move(*miyako::StatePartitionScratch<compiled_simd::action_count, N>::open());
    madi::REQUIRE!(compiled_simd::partition_by_state(wb, part).has_value());
    auto small = std::move(*miyako::StatePartitionScratch<compiled_simd::action_count, 1>::open());
    madi::EXPECT!(!compiled_simd::partition_by_state(wb, small).has_value());
    const std::size_t total_partitioned =
        part.entities_for(0).size() + part.entities_for(1).size() + part.entities_for(2).size();
    madi::EXPECT!(total_partitioned == N);
    for (const reisa::entity e : part.entities_for(0))
        madi::EXPECT!(state_of(wb, e) == 0u);
}

void bt_stateful_ai_memory_progression() {
    {
        auto w=std::move(*bt::Party::open());
        auto spawn=[&](float health){return *w.spawn(AiState{},TriggerMask{},bt::Transform{},bt::Health{health},bt::Progress{});};
        auto fast=spawn(80), slow=spawn(30), idle=spawn(0);
        madi::REQUIRE!(bt::guarded::step_fused(w,1).has_value());
        madi::EXPECT!(w.get<bt::Progress>(fast)->seq_0==1 && w.get<AiState>(fast)->current_state==2);
        madi::EXPECT!(w.get<AiState>(slow)->current_state==1 && w.get<AiState>(idle)->current_state==3);
        madi::REQUIRE!(bt::guarded::step_fused(w,1).has_value());
        madi::EXPECT!(w.get<bt::Transform>(fast)->y==5 && w.get<bt::Progress>(fast)->seq_0==0);
    }
    using namespace bt;
    auto w = std::move(*StatefulWorld::open({}));
    const auto e = *w.spawn(
        miyako::AiState{miyako::bt_state_id_of<StatefulBrain, "Charge">(), 0u, 0u, 0u},
        miyako::TriggerMask{}, Transform{}, StatefulMemory{});

    auto scheduled = std::move(*StatefulWorld::open({}));
    auto dedicated = std::move(*StatefulWorld::open({}));
    auto fused = std::move(*StatefulWorld::open({}));
    for (auto *world : {&scheduled, &dedicated, &fused}) {
        (void)world->spawn(AiState{}, TriggerMask{}, Transform{}, StatefulMemory{});
        world->resource<tick_dt>().seconds = 1.0f / 60.0f;
    }
    auto ex = std::move(*hoshino::executor::open({.workers = 2}));
    auto commands = std::move(*reisa::command_set<StatefulWorld>::open({.workers = compiled_stateful::Schedule::widest}));
    for (unsigned tick = 0; tick < 32; ++tick) {
        compiled_stateful::eval_conditions(scheduled);
        compiled_stateful::eval_transitions(scheduled);
        madi::REQUIRE!(compiled_stateful::commit_transitions(scheduled, tick).has_value());
        madi::REQUIRE!(compiled_stateful::Schedule::run(scheduled, *ex, commands).has_value());
        madi::REQUIRE!(compiled_stateful::commit_transitions(scheduled, tick).has_value());
        madi::REQUIRE!(compiled_stateful::step_fused(fused, 1.0f / 60.0f, tick).has_value());
        madi::REQUIRE!(dedicated_stateful::step_fused(dedicated, 1.0f / 60.0f, tick).has_value());
        for (auto *other : {&scheduled, &dedicated}) {
            const auto state = *other->get<AiState>(e), ref = *fused.get<AiState>(e);
            const auto mem = *other->get<StatefulMemory>(e), expected = *fused.get<StatefulMemory>(e);
            madi::EXPECT!(state.current_state == ref.current_state && state.state_ticks == ref.state_ticks);
            madi::EXPECT!(mem.rep_2 == expected.rep_2 && mem.seq_1 == expected.seq_1 && mem.cd_0 == expected.cd_0);
            madi::EXPECT!(other->get<Transform>(e)->x == fused.get<Transform>(e)->x);
            madi::EXPECT!(other->get<Transform>(e)->y == fused.get<Transform>(e)->y);
        }
    }

    madi::REQUIRE!(compiled_stateful::step_fused(w, 1.0f / 60.0f, 0u).has_value());
    madi::EXPECT!(w.get<StatefulMemory>(e)->rep_2 == 1u);
    madi::EXPECT!(state_of(w, e) == miyako::bt_state_id_of<StatefulBrain, "Charge">());

    madi::REQUIRE!(compiled_stateful::step_fused(w, 1.0f / 60.0f, 1u).has_value());
    madi::EXPECT!(w.get<StatefulMemory>(e)->rep_2 == 0u);
    madi::EXPECT!(w.get<StatefulMemory>(e)->seq_1 == 1u);
    madi::EXPECT!(state_of(w, e) == miyako::bt_state_id_of<StatefulBrain, "Strike">());

    madi::REQUIRE!(compiled_stateful::step_fused(w, 1.0f / 60.0f, 2u).has_value());
    madi::EXPECT!(w.get<StatefulMemory>(e)->cd_0 > 0u);
    madi::EXPECT!(w.get<StatefulMemory>(e)->seq_1 == 0u);
    madi::EXPECT!(w.get<Transform>(e)->y > 0.0f);
}

}
