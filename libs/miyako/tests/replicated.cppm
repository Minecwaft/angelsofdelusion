export module miyako_tests.replicated;
import std;
import sunna;
import reisa;
import reisa.sunna;
import miyako.ecs;
import madi.bench;
import madi;

export namespace miyako::tests {
[[=madi::Suite{"rollback","two generated AI layers replay shared inputs, RNG and singleton state"}]]
void layered_replay();
}

module :private;
namespace miyako::tests::layers {
struct [[=reisa::resource{},=reisa::replicated{}]] Round { unsigned enabled,total; };
struct [[=reisa::soa{}]] Mood { unsigned current_state,next_state,state_ticks,flags; };
struct [[=reisa::soa{}]] Signals { unsigned bits; };
using W=reisa::world<reisa::schema<reisa::capacity<8>,AiState,Mood,Signals,AiRng,Round,tick_dt,
    AiTransitionEvent,AiTransitionEvent4K>>;
using Custom=model_components<Mood,Signals,AiTransitionEvent4K>;
using Move=StateMachine<State<"Stay",Transition<"Go",[](const Round& r){return r.enabled!=0;}>>,
    State<"Go",Transition<"Stay",[](const Round& r){return r.enabled==0;}>>>;
namespace move { miyako::compile_fsm<Move,W,group<AiState>>!(); }
using React=BehaviorTree<Selector<Sequence<Condition<"Active",[](const Round& r){return r.enabled!=0;}>,
    Action<"Look">>,Action<"Rest">>>;
namespace react { miyako::compile_bt<React,W,group<Mood,Signals>,ActionBindings<>,Custom>!(); }
struct [[=sunna::wire{}]] command { unsigned enabled; };
struct Sim {
    static constexpr auto disclosure=sunna::input_disclosure::shared;
    using input=command;
    static reisa::result<void> reconstruct(W& w,sunna::tick) noexcept {
        w.events<AiTransitionEvent>().clear();
        w.events<AiTransitionEvent4K>().clear();
        w.resource<tick_dt>()={};
        return {};
    }
    static reisa::result<void> step(W& w,std::span<const command> commands,sunna::tick) noexcept {
        auto& round=w.resource<Round>();
        round.enabled=commands[0].enabled;
        w.query<reisa::write<AiRng>>().each([&](reisa::entity,AiRng& rng){round.total^=rng.next_u32();});
        move::step_fused(w,1)??;
        react::step_fused(w,1)??;
        return {};
    }
};
using Game=reisa::replicated_game<W,Sim,reisa::local_only<>,
    reisa::reconstructed<tick_dt,AiTransitionEvent,AiTransitionEvent4K>,reisa::replicate<AiState,AiRng,Mood,Signals>>;
using Layout=sunna::replicated_layout<Game::state>;
auto digest(const Game::state& s) {
    std::array<std::byte,Layout::bytes> bytes{};
    Layout::save(s,bytes);
    return sunna::state_hash128(bytes);
}
}
namespace miyako::tests {
void layered_replay() {
    using namespace layers;
    auto a=std::move(*W::open()),b=std::move(*W::open()),scratch=std::move(*W::open());
    auto e=*a.spawn(AiState{},AiRng{},Mood{1,1,0,0},Signals{});
    auto reference=*Game::bind(a),active=reference,prior=reference;
    active.world=&b;
    Game::staged_replay replay{scratch};
    std::array<command,2> choices{{{0},{1}}};
    auto inputs=[&](auto tick){return std::span<const command>{&choices[tick%2],1};};
    using namespace miyako::content;
    constexpr node behavior[]{{1,kind::selector,1,2},{2,kind::sequence,3,2},
                              {3,kind::action,0,0,1},{4,kind::condition,0,0,63},{5,kind::action,0,0,0}};
    auto program=tree<5,8>::compile(behavior,1,64,2);
    madi::REQUIRE!(program.has_value());
    execution<5> cursor{};
    std::array<bool,64> flags{};
    std::array outcomes{outcome::success,outcome::success};
    bool ok=true;
    auto audit=madi::bench::count([&]{
        for(unsigned start=0;start<10000;start+=8) {
            for(unsigned i=1;i<=8;++i) {
                if(!Game::step(reference,inputs(start+i),start+i)) {ok=false;return;}
                flags[63]=i%2;
                auto decision=program->step(cursor,flags,outcomes,start+i);
                if(!decision || decision->actions.size()!=1 || decision->actions[0]!=a.get<Mood>(e)->current_state ||
                   a.get<AiState>(e)->current_state!=i%2 || a.get<Mood>(e)->current_state==i%2) {ok=false;return;}
            }
            if(!replay.run(active,prior,start,start+8,inputs) || digest(active)!=digest(reference)) {ok=false;return;}
        }
    });
    madi::EXPECT!(ok && audit && audit->allocations_tracked && !audit->allocations);
}
}
