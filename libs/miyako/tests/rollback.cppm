export module miyako_tests.rollback;
import std;
import reisa;
import hoshino;
import miyako.ecs;
import madi;

export namespace miyako::tests {

[[=madi::Suite{"rollback", "10000-tick AI determinism, forced rollback replay, and XOR delta recovery"}]]
void ai_determinism_and_rollback();

[[=madi::Suite{"rollback", "folded reactive decisions match traced and pending transitions"}]]
void reactive_commit();

}

module :private;

namespace miyako::tests::coop {

struct [[=reisa::soa{}]] Health {
    float current{100.0f};
    float max{100.0f};
};

struct [[=reisa::soa{}]] Perception {
    float distance{12.0f};
    float aggro{0.0f};
};

struct Transform {
    float x{};
    float y{};
};

inline void flee_fn(Transform& t, miyako::AiRng& rng, float dt) {
    t.x -= (4.0f + rng.next_unit_f32()) * dt;
}

inline void melee_fn(Transform& t, miyako::AiRng& rng, float dt) {
    t.y += (2.0f + rng.next_unit_f32()) * dt;
}

inline void wander_fn(Transform& t, miyako::AiRng& rng, float dt) {
    t.x += (1.0f + rng.next_unit_f32() * 0.25f) * dt;
}

using CoopBrain = miyako::BehaviorTree<
    miyako::Selector<
        miyako::Sequence<
            miyako::Condition<"IsDying", miyako::lt<&Health::current, 10.0f>>,
            miyako::Action<"Flee", flee_fn>
        >,
        miyako::Sequence<
            miyako::Condition<"InMelee", miyako::lt<&Perception::distance, 2.5f>>,
            miyako::Action<"MeleeStrike", melee_fn>
        >,
        miyako::Action<"Wander", wander_fn>
    >
>;

using CoopAiGroup = miyako::group<
    miyako::AiState, miyako::TriggerMask, miyako::AiRng, Health, Perception, Transform>;
using CoopWorld = reisa::world<reisa::schema<reisa::capacity<64>, miyako::AiState, miyako::TriggerMask,
                                             miyako::AiRng, Health, Perception, Transform,
                                             miyako::AiTransitionEvent4K, miyako::tick_dt>>;

namespace compiled_coop {
    miyako::compile_bt<CoopBrain, CoopWorld, CoopAiGroup, miyako::ActionBindings<>, miyako::AiTransitionEvent4K>!();
}

constexpr float dt = 1.0f / 60.0f;

// Stimuli are inputs: applied before the tick they belong to, identically on every replay.
void stimulus(CoopWorld& w, const std::vector<reisa::entity>& bosses, std::uint32_t tick) {
    if (tick == 4000u)
        for (auto e : bosses) (void)w.patch<Perception>(e, [](Perception& p) { p.distance = 1.5f; });
    if (tick == 8000u)
        for (auto e : bosses) (void)w.patch<Health>(e, [](Health& h) { h.current = 5.0f; });
}

void tick_coop(CoopWorld& w, const std::vector<reisa::entity>& bosses, std::uint32_t tick) {
    stimulus(w, bosses, tick);
    madi::REQUIRE!(compiled_coop::step_fused(w, dt, tick).has_value());
    w.advance();
}

struct Session {
    CoopWorld w;
    std::vector<reisa::entity> bosses;
};

Session make_session(std::uint64_t seed) {
    Session s{std::move(*CoopWorld::open({})), {}};
    for (std::uint32_t i = 0; i < 24; ++i) {
        s.bosses.push_back(*s.w.spawn(
            miyako::AiState{miyako::bt_state_id_of<CoopBrain, "Wander">(), 0u, 0u, 0u}, miyako::TriggerMask{},
            miyako::AiRng{hoshino::rng{seed + i}}, Health{50.0f + static_cast<float>(i), 100.0f},
            Perception{10.0f, 0.0f}, Transform{}));
    }
    return s;
}

}

namespace miyako::tests {

void reactive_commit() {
    using namespace coop;
    struct observer {
        unsigned calls{};
        void on_trace(const trace_event&) noexcept { ++calls; }
    } sink;
    auto direct = make_session(99), ordered = make_session(99);
    for (unsigned t : {4000u, 8000u, 8001u}) {
        stimulus(direct.w, direct.bosses, t);
        stimulus(ordered.w, ordered.bosses, t);
        if (t == 8001u) {
            // An entity outside the perception group has an outstanding request.
            // It must be committed even when this tree emits no changes.
            for (auto* session : {&direct, &ordered}) {
                auto e = *session->w.spawn(AiState{0, 1, 17, 0});
                session->w.events<AiTransitionEvent4K>().mark_target(e);
            }
        }
        madi::REQUIRE!(compiled_coop::step_fused(direct.w, dt, t).has_value());
        madi::REQUIRE!(compiled_coop::step_fused(ordered.w, dt, t, trace_ref::bind(sink)).has_value());
        madi::EXPECT!(reisa::world_hash(direct.w) == reisa::world_hash(ordered.w));
        madi::EXPECT!(direct.w.events<AiTransitionEvent4K>().current().empty());
    }
    madi::EXPECT!(sink.calls == 49u);
}

void ai_determinism_and_rollback() {
    using namespace coop;
    constexpr std::uint32_t ticks = 10000u;

    auto a = make_session(0xCAFE12345678ULL);
    auto b = make_session(0xCAFE12345678ULL);
    for (std::uint32_t t = 0; t < ticks; ++t) {
        tick_coop(a.w, a.bosses, t);
        tick_coop(b.w, b.bosses, t);
    }
    madi::EXPECT!(reisa::world_hash(a.w) == reisa::world_hash(b.w));
    madi::EXPECT!(a.w.get<miyako::AiState>(a.bosses[0])->current_state ==
                  miyako::bt_state_id_of<CoopBrain, "Flee">());

    std::optional<reisa::hash128> reference;
    for (unsigned workers : {1u, 2u, 4u, 8u}) {
        auto ex = std::move(*hoshino::executor::open({.workers = workers}));
        auto cmds = std::move(*reisa::command_set<CoopWorld>::open({.workers = compiled_coop::Schedule::widest}));
        for (int repetition = 0; repetition < 2; ++repetition) {
            auto s = make_session(0xCAFE12345678ULL);
            s.w.resource<tick_dt>().seconds = dt;
            for (unsigned tick = 0; tick < ticks; ++tick) {
                stimulus(s.w, s.bosses, tick);
                compiled_coop::eval_conditions(s.w);
                compiled_coop::eval_transitions(s.w);
                madi::REQUIRE!(compiled_coop::commit_transitions(s.w, tick).has_value());
                madi::REQUIRE!(compiled_coop::Schedule::run(s.w, *ex, cmds).has_value());
                s.w.advance();
            }
            const auto digest = reisa::world_hash(s.w);
            if (!reference) reference = digest;
            madi::EXPECT!(*reference == digest);
            for (auto e : s.bosses) {
                madi::EXPECT!(s.w.get<Transform>(e)->x == a.w.get<Transform>(e)->x);
                madi::EXPECT!(s.w.get<Transform>(e)->y == a.w.get<Transform>(e)->y);
            }
        }
    }

    auto c = make_session(0xCAFE12345678ULL);
    auto ring = std::move(*reisa::rollback_ring::open({.slots = 32, .bytes_per_slot = reisa::state_size(c.w) * 2}));
    for (std::uint32_t t = 0; t < ticks; ++t) {
        madi::REQUIRE!(ring.save(c.w, t).has_value());
        tick_coop(c.w, c.bosses, t);
        if (t % 1000u == 999u) {
            madi::REQUIRE!(ring.restore(c.w, t - 7u).has_value());
            for (std::uint32_t r = t - 7u; r <= t; ++r)
                tick_coop(c.w, c.bosses, r);
        }
    }
    madi::EXPECT!(reisa::world_hash(c.w) == reisa::world_hash(a.w));

    auto host = make_session(0xABCD01020304ULL);
    auto client = make_session(0xABCD01020304ULL);
    for (std::uint32_t t = 0; t < 4200u; ++t) {
        tick_coop(host.w, host.bosses, t);
        madi::REQUIRE!(compiled_coop::step_fused(client.w, dt, t).has_value()); // no stimulus: misprediction
        client.w.advance();
    }
    madi::EXPECT!(reisa::world_hash(client.w) != reisa::world_hash(host.w));
    std::vector<std::byte> base(reisa::state_size(client.w)), target(reisa::state_size(host.w));
    const auto base_n = reisa::save_state(client.w, base);
    const auto target_n = reisa::save_state(host.w, target);
    madi::REQUIRE!(base_n.has_value() && target_n.has_value());
    std::vector<std::byte> delta(reisa::max_delta_bytes(*base_n, *target_n));
    const auto delta_n = reisa::encode_delta(std::span(base).first(*base_n), std::span(target).first(*target_n), delta);
    madi::REQUIRE!(delta_n.has_value());
    std::vector<std::byte> image(std::max(*base_n, *target_n));
    std::memcpy(image.data(), base.data(), *base_n);
    const auto image_n = reisa::apply_delta(image, *base_n, std::span(delta).first(*delta_n));
    madi::REQUIRE!(image_n.has_value());
    madi::REQUIRE!(reisa::restore_state(client.w, std::span(image).first(*image_n)).has_value());
    madi::EXPECT!(reisa::world_hash(client.w) == reisa::world_hash(host.w));
}

}
