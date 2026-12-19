export module miyako_tests.fsm_dsl;
import std;
import reisa;
import hoshino;
import miyako.ecs;
import madi.bench;
import madi;

export namespace miyako::tests {

[[=madi::Suite{"fsm", "pure C++29 StateMachine DSL transitions, hooks, and zero allocations"}]]
void fsm_dsl_and_hooks();

[[=madi::Suite{"fsm", "5000 ordered transitions through the compact queue and mid-tick restore"}]]
void compact_burst();

[[=madi::Suite{"fsm", "hook-free fused transitions agree with ordered trace delivery"}]]
void direct_commit();
[[=madi::Suite{"fsm","two model policies share a read-only resource and commit independently"}]]
void layered();

}

module :private;

namespace miyako::tests::fsm_cases {

struct Perception {
    float distance{12.0f};
    float aggro{0.0f};
};

struct Health {
    float current{100.0f};
    float max{100.0f};
};

struct Movement {
    float x{};
    float enter_count{};
    float exit_count{};
};

inline void move_patrol(Movement& m, float dt) {
    m.x += 1.5f * dt;
}

inline void melee_strike(Movement& m, float dt) {
    m.x += 4.0f * dt;
}

inline void sprint_flee(Movement& m, float dt) {
    m.x -= 6.0f * dt;
}

inline void on_enter_hook(Movement& m) {
    m.enter_count += 1.0f;
}

inline void on_exit_hook(Movement& m) {
    m.exit_count += 1.0f;
}

using GoblinBehavior = miyako::StateMachine<
    miyako::State<"Patrol",
        miyako::Do<move_patrol>,
        miyako::OnExit<on_exit_hook>,
        miyako::Transition<"Flee",   [](const Health& h) { return h.current < 10.0f; }>,
        miyako::Transition<"Attack", [](const Perception& p) { return p.distance < 5.0f; }>
    >,
    miyako::State<"Attack",
        miyako::Do<melee_strike>,
        miyako::OnEnter<on_enter_hook>,
        miyako::Transition<"Flee",   [](const Health& h) { return h.current < 10.0f; }>,
        miyako::Transition<"Patrol", [](const Perception& p) { return p.distance > 10.0f; }>
    >,
    miyako::State<"Flee",
        miyako::Do<sprint_flee>,
        miyako::OnEnter<on_enter_hook>,
        miyako::Transition<"Patrol", [](const Health& h) { return h.current >= 50.0f; }>
    >
>;

static_assert(miyako::validate_fsm<GoblinBehavior>());
static_assert(miyako::all_states_reachable<GoblinBehavior>());
static_assert(miyako::has_no_dead_ends<GoblinBehavior>());
static_assert(miyako::state_count_of<GoblinBehavior>() == 3u);
static_assert(miyako::state_id_of<GoblinBehavior, "Patrol">() == 0u);
static_assert(miyako::state_id_of<GoblinBehavior, "Attack">() == 1u);
static_assert(miyako::state_id_of<GoblinBehavior, "Flee">() == 2u);

using DisconnectedFsm = miyako::StateMachine<
    miyako::State<"Start", miyako::Terminal>,
    miyako::State<"Orphan", miyako::Transition<"Start", [](const Health& h) { return h.current <= 0.0f; }>>
>;
static_assert(miyako::validate_fsm<DisconnectedFsm>());
static_assert(!miyako::all_states_reachable<DisconnectedFsm>());
static_assert(miyako::has_no_dead_ends<DisconnectedFsm>());

using GoblinGroup = miyako::group<miyako::AiState, Perception, Health, Movement>;
using GoblinWorld = reisa::world<reisa::schema<reisa::capacity<128>, miyako::AiState, Perception, Health, Movement,
                                               miyako::AiTransitionEvent4K, miyako::tick_dt>>;

namespace no_hooks {
    using Model = StateMachine<State<"Patrol", Do<move_patrol>,
        Transition<"Attack", [](const Health& h) { return h.current < 10.0f; }>>,
        State<"Attack", Do<melee_strike>, Transition<"Patrol", [](const Health& h) { return h.current >= 10.0f; }>>>;
    miyako::compile_fsm<Model, GoblinWorld, GoblinGroup, AiTransitionEvent4K>!();
}

namespace compiled_goblin {
    miyako::compile_fsm<GoblinBehavior, GoblinWorld, GoblinGroup, miyako::AiTransitionEvent4K>!();
}

struct [[=reisa::resource{}]] Rules { unsigned enabled; };
struct [[=reisa::soa{}]] Mood { unsigned current_state,next_state,state_ticks,flags; };
struct [[=reisa::soa{}]] Signals { unsigned bits; };
using Layers=reisa::world<reisa::schema<AiState,Mood,Signals,Rules,Movement,tick_dt,
    AiTransitionEvent4K,AiTransitionEvent>>;
using Custom=model_components<Mood,Signals,AiTransitionEvent4K>;
inline void update_movement(const Rules& r,Movement& m) noexcept { m.x+=r.enabled; }
using Travel=StateMachine<State<"Stay",Do<update_movement>,
    Transition<"Go",[](const Rules& r){return r.enabled!=0;}>>,
    State<"Go",Transition<"Stay",[](const Rules& r){return r.enabled==0;}>>>;
namespace travel {
    miyako::compile_fsm<Travel,Layers,group<AiState,Movement>,model_components<AiState,void,AiTransitionEvent>>!();
}
using React=BehaviorTree<Selector<Sequence<Condition<"Active",[](const Rules& r){return r.enabled!=0;}>,
    Action<"Look">>,Action<"Rest">>>;
namespace react {
    miyako::compile_bt<React,Layers,group<Mood,Signals>,ActionBindings<>,Custom>!();
}

struct count_sink {
    std::uint32_t n = 0;
    void on_trace(const miyako::trace_event&) noexcept { ++n; }
};

}

namespace miyako::tests {

void layered() {
    using namespace fsm_cases;
    auto w=std::move(*Layers::open({.capacity=4}));
    auto e=*w.spawn(AiState{},Mood{1,1,0,0},Signals{},Movement{});
    w.resource<Rules>().enabled=1;
    count_sink sink;
    auto trace=trace_ref::bind(sink);
    madi::REQUIRE!(travel::step_fused(w,1,1,trace).has_value());
    madi::REQUIRE!(react::step_fused(w,1,1,trace).has_value());
    madi::EXPECT!(w.get<AiState>(e)->current_state==1 && w.get<Mood>(e)->current_state==0);
    madi::EXPECT!(w.get<Movement>(e)->x==1 && sink.n==2);
    w.resource<Rules>().enabled=0;
    madi::REQUIRE!(travel::step_fused(w,1).has_value());
    madi::REQUIRE!(react::step_fused(w,1).has_value());
    madi::EXPECT!(w.get<AiState>(e)->current_state==0 && w.get<Mood>(e)->current_state==1);
    using Tasks=travel::Schedule;
    auto ex=std::move(*hoshino::executor::open({.workers=1}));
    auto cmds=std::move(*reisa::command_set<Layers>::open({.workers=Tasks::widest}));
    w.resource<Rules>().enabled=3;
    madi::REQUIRE!(Tasks::run(w,*ex,cmds).has_value());
    madi::EXPECT!(w.get<Movement>(e)->x==4);
}

void direct_commit() {
    using namespace fsm_cases;
    auto a = std::move(*GoblinWorld::open({})), b = std::move(*GoblinWorld::open({}));
    count_sink sink;
    for (auto* w : {&a, &b})
        for (unsigned i = 0; i < 32; ++i)
            madi::REQUIRE!(w->spawn(AiState{0, 0, 8, 0}, Perception{}, Health{float(i)}, Movement{}).has_value());
    for (unsigned t = 0; t < 3; ++t) {
        madi::REQUIRE!(no_hooks::step_fused(a, 1.0f, t).has_value());
        madi::REQUIRE!(no_hooks::step_fused(b, 1.0f, t, trace_ref::bind(sink)).has_value());
        madi::EXPECT!(reisa::world_hash(a) == reisa::world_hash(b));
    }
    madi::EXPECT!(sink.n == 10u);
}

void compact_burst() {
    using namespace fsm_cases;
    auto w = std::move(*GoblinWorld::open({.capacity = 5000}));
    {
        auto temp = std::move(*GoblinWorld::open({}));
        const auto e = *temp.spawn(AiState{0, 1, 17, 0});
        temp.events<AiTransitionEvent4K>().mark_target(e);
        auto missing = compiled_goblin::commit_transitions(temp);
        madi::EXPECT!(!missing && missing.error() == reisa::error::component_missing);
        madi::EXPECT!(temp.get<AiState>(e)->current_state == 0 && temp.get<AiState>(e)->state_ticks == 17);
        madi::REQUIRE!(temp.insert(e, Movement{}).has_value());
        madi::REQUIRE!(compiled_goblin::commit_transitions(temp).has_value());
        madi::EXPECT!(temp.get<Movement>(e)->enter_count == 1 && temp.get<Movement>(e)->exit_count == 1);
    }
    for (unsigned i = 0; i < 5000; ++i)
        madi::REQUIRE!(w.spawn(AiState{}, Perception{2, 0}, Health{}, Movement{}).has_value());
    auto &queue = w.events<AiTransitionEvent4K>();
    const auto audit = madi::bench::count([&] {
        madi::REQUIRE!(compiled_goblin::step_fused(w, 0).has_value());
    });
    madi::REQUIRE!(audit && audit->allocations == 0);
    madi::EXPECT!(queue.dropped() == 0 && queue.current().empty());
    for (unsigned i = 0; i < 5000; ++i) {
        const auto e = w.at(i);
        madi::REQUIRE!(w.get<AiState>(e)->current_state == 1);
        madi::REQUIRE!(w.set(e, AiState{}).has_value());
        madi::REQUIRE!(w.set(e, Movement{}).has_value());
    }
    // Reverse the producers so the indexed tail must precede the dense prefix.
    for (unsigned i = 5000; i-- > 0;) {
        madi::REQUIRE!(w.patch<AiState>(w.at(i), [](AiState &a) { a.next_state = 1; }).has_value());
        queue.mark_target(w.at(i));
    }
    std::vector<std::byte> image(reisa::state_size(w));
    madi::REQUIRE!(reisa::save_state(w, image).has_value());
    struct ordered_sink {
        unsigned next = 0;
        bool ordered = true;
        void on_trace(const trace_event &e) noexcept { ordered &= e.target.index() == next++; }
    } sink;
    auto trace = trace_ref::bind(sink);
    madi::REQUIRE!(compiled_goblin::commit_transitions(w, 0, trace).has_value());
    madi::EXPECT!(sink.ordered && sink.next == 5000);
    madi::REQUIRE!(reisa::restore_state(w, image).has_value());
    // Slot zero is in the indexed tail. A new occupant must not inherit its decision.
    const auto old = w.at(0);
    madi::REQUIRE!(w.destroy(old).has_value());
    const auto fresh = *w.spawn(AiState{0, 1}, Perception{}, Health{}, Movement{});
    madi::REQUIRE!(fresh.index() == old.index() && fresh != old);
    madi::REQUIRE!(compiled_goblin::commit_transitions(w).has_value());
    madi::EXPECT!(w.get<AiState>(fresh)->current_state == 0);
    madi::REQUIRE!(reisa::restore_state(w, image).has_value());
    sink = {};
    // Revisions of pending decisions must not run hooks twice.
    madi::REQUIRE!(compiled_goblin::step_fused(w, 0, 0, trace).has_value());
    madi::EXPECT!(sink.ordered && sink.next == 5000 && queue.dropped() == 0 && queue.current().empty());
    for (unsigned i = 0; i < 5000; ++i) {
        const auto e = w.at(i);
        madi::EXPECT!(w.get<AiState>(e)->current_state == 1);
        madi::EXPECT!(w.get<Movement>(e)->enter_count == 1 && w.get<Movement>(e)->exit_count == 1);
    }
}

void fsm_dsl_and_hooks() {
    using fsm_cases::GoblinBehavior;
    auto w = std::move(*fsm_cases::GoblinWorld::open({}));
    const std::uint32_t patrol = miyako::state_id_of<GoblinBehavior, "Patrol">();
    const auto e0 = *w.spawn(miyako::AiState{patrol, 0u, 0u, 0u}, fsm_cases::Perception{3.0f, 1.0f},
                             fsm_cases::Health{80.0f, 100.0f}, fsm_cases::Movement{});
    const auto e1 = *w.spawn(miyako::AiState{patrol, 0u, 0u, 0u}, fsm_cases::Perception{2.0f, 1.0f},
                             fsm_cases::Health{5.0f, 100.0f}, fsm_cases::Movement{});

    fsm_cases::count_sink sink;
    const auto trace = miyako::trace_ref::bind(sink);
    madi::REQUIRE!(fsm_cases::compiled_goblin::step_fused(w, 1.0f / 60.0f, 0u, trace).has_value());
    const auto measured = madi::bench::count([&] {
        for (std::uint32_t tick = 1; tick < 60; ++tick) {
            madi::REQUIRE!(fsm_cases::compiled_goblin::step_fused(w, 1.0f / 60.0f, tick, trace).has_value());
        }
    });

    madi::REQUIRE!(measured.has_value());
    madi::EXPECT!(measured->allocations == 0u);
    madi::EXPECT!(w.get<miyako::AiState>(e0)->current_state == miyako::state_id_of<GoblinBehavior, "Attack">());
    madi::EXPECT!(w.get<miyako::AiState>(e1)->current_state == miyako::state_id_of<GoblinBehavior, "Flee">());
    madi::EXPECT!(w.get<fsm_cases::Movement>(e0)->exit_count == 1.0f);
    madi::EXPECT!(w.get<fsm_cases::Movement>(e0)->enter_count == 1.0f);
    madi::EXPECT!(w.get<fsm_cases::Movement>(e1)->exit_count == 1.0f);
    madi::EXPECT!(w.get<fsm_cases::Movement>(e1)->enter_count == 1.0f);
    madi::EXPECT!(sink.n == 2u);

    const float x0 = w.get<fsm_cases::Movement>(e0)->x, x1 = w.get<fsm_cases::Movement>(e1)->x;
    w.resource<miyako::tick_dt>().seconds = 1.0f;
    using Schedule = fsm_cases::compiled_goblin::Schedule;
    auto ex = std::move(*hoshino::executor::open({.workers = 2}));
    auto cmds = std::move(*reisa::command_set<fsm_cases::GoblinWorld>::open({.workers = Schedule::widest}));
    madi::EXPECT!(Schedule::run(w, *ex, cmds).has_value());
    madi::EXPECT!(w.get<fsm_cases::Movement>(e0)->x == x0 + 4.0f);
    madi::EXPECT!(w.get<fsm_cases::Movement>(e1)->x == x1 - 6.0f);
}

}
