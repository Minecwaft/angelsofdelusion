export module mojo.coop;
import std;
import ibuki;
import sunna;
import hoshino;
import mojo.input;
import mojo.stage;
export import mojo.step;

export namespace mojo::sim {
inline constexpr unsigned players=2;
// Co-op deviation: only a committed choice crosses the network. Distinguish
// the two cards sharing world_complete so a late vote cannot skip an award.
enum class action : unsigned { none, world, stage_card, help, complete, award, equip, infuse, retry, quit, restart, end_run };
struct [[=sunna::wire{}]] decision {
    unsigned generation{};
    action kind{};
    unsigned value{};
};
inline action prompt(const World &w) noexcept {
    if(w.flow==phase::world_hold) return action::world;
    if(w.flow==phase::stage_hold) return action::stage_card;
    if(w.flow==phase::help) return action::help;
    if(w.flow==phase::world_complete) return w.mods.elapsed<200?action::complete:action::award;
    return action::none;
}
template<unsigned N> requires(N>1) struct party<N> {
    static_assert(N>0 && N<=32);
    // Co-op deviation: World supplies reusable solo step storage. Only its
    // board is shared. Restore the active body from slot zero after rollback.
    [[=sunna::replicated, =sunna::base_only{^^board_state}]] World world{};
    [[=sunna::replicated]] std::array<marble_state,N> balls{};
    [[=sunna::replicated]] std::array<unsigned,N> ghost{};
    [[=sunna::replicated]] unsigned active{}, out{}, generation{};
    // Co-op deviation: retain transient events across missing snapshots.
    // Predicted effects can be rebuilt without replaying confirmed audio.
    [[=sunna::replicated]] std::array<std::array<TickEvents,N>,8> history{};

    const board *level{};
    std::array<TickEvents,N> events{};
    std::array<decision,N> pending{};
    // Co-op deviation: keep independent follow filters outside the rollback image.
    std::array<camera_state,N> cameras{};
    void after_restore() noexcept {
        balls[0].load(world);
        cameras={};
        static_cast<camera_state &>(world)={};
        events={};
    }
    unsigned stage() const noexcept { return world.goal.stage; }
    bool alive(unsigned i) const noexcept pre(i<N) {return (active & ~out) & (1u<<i);}
    World view(unsigned i) const noexcept pre(i<N) {
        World w=world;
        if (!active || campaign::golf(world.goal.stage)) return w;
        if (!alive(i) && (active & ~out)) i=std::countr_zero(active & ~out);
        balls[i].load(w);
        static_cast<camera_state &>(w)=cameras[i];
        w.blend=world.blend;
        return w;
    }
    // Co-op deviation: restore the single saved boost to independent meters.
    // Only the host inherits the saved model. Retries restore each entry budget.
    void spawn(bool initial,bool retry=false) noexcept {
        ++generation;
        history={};
        out=0;
        for(unsigned i=0;i<N;++i) {
            ghost[i]=active & ~(1u<<i);
            cameras[i]=world;
            marble_state w=world;
            if(i && initial) w.selected=0;
            if(i && !initial) {
                const auto &old=balls[i];
                w.selected=old.selected;
                if(retry || campaign::number(world.goal.stage)!=1)
                    w.used=w.entry_turbo=retry?old.entry_turbo:old.used;
            }
            balls[i].save(w);
        }
    }
    void begin(World w,unsigned mask) noexcept {
        world=w;active=mask;world.result.records={};spawn(true);
    }
    static float extent(const marble_state &w) noexcept {return radius*(w.active==effect::shrink?.6f:1.f);}
    // Co-op deviation: use Golf's equal-mass response with actual radii.
    // Spawn overlap suppresses only this pair, until its first separation.
    void collide(unsigned i,unsigned j,point start_delta={}) noexcept pre(i<N && j<N && i!=j) {
        auto &a=balls[i];
        auto &b=balls[j];
        if (world.energy.shattered || a.respawn || b.respawn || a.traveling() || b.traveling() || a.diode_phase || b.diode_phase) return;
        auto d=a.position-b.position;
        float length=std::sqrt(squared(d)), limit=extent(a)+extent(b);
        if(ghost[i]&(1u<<j)) {
            if(length>=limit) {ghost[i]&=~(1u<<j);ghost[j]&=~(1u<<i);}
            return;
        }
        // Co-op deviation: two boosted or shrunk balls can pass through each
        // other in one step. Resolve on the first contact plane, never across a warp.
        auto n=length>0?d*(1/length):point{1,0,0};
        bool hit=length<limit;
        if(!events[i].relocated && !events[j].relocated && dot(d,d-start_delta)>=0) {
            auto v=d-start_delta;
            float c=squared(start_delta)-limit*limit, b=dot(start_delta,v);
            float disc=b*b-squared(v)*c;
            if(c>=0 && b<0 && disc>0) {
                n=ibuki::normalized(start_delta+v*(c/(std::sqrt(disc)-b)));
                hit=true;
            }
        }
        if(!hit) return;
        auto offset=n*((limit-dot(d,n))*.5f);
        float approach=dot(a.velocity-b.velocity,n);
        if(approach<0) {
            auto impulse=n*(-.75f*approach);
            a.velocity=a.velocity+impulse;b.velocity=b.velocity-impulse;
            if(approach<-1.f) events[i].pair_hits|=1u<<j;
        }
        auto &l=sim::level(*level,world);
        // Co-op deviation: stop pair separation at thin faces. Only move_marble may trigger objects or cues.
        auto push=[&](marble_state &w,point displacement) noexcept {
            float r=extent(w);
            for(unsigned step=0;step<16;++step) {
                float ds=squared(displacement);
                bool last=ds<=.25f*r*r;
                auto part=last?displacement:displacement*(.5f*r/std::sqrt(ds));
                auto p=w.position+part;
                contact c{};c.distance=r;
                unsigned riding{};
                query_stage(l,world,p,r,c,riding);
                for(unsigned k=0;k<l.layout.elements.size();++k) {
                    auto &el=l.layout.elements[k];
                    auto &trait=stage::traits_of(el.kind_enum());
                    if(!trait.collision_rsid || trait.actor_type==5 || is_infuser_kind(el.kind) || world.broken.test(k)) continue;
                    auto &mesh=trait.collision_rsid==3015?level->block:level->wall;
                    contact hit{};hit.distance=c.distance;
                    if(!query(el.local(p-el.center),mesh,trait.actor_type,hit,trait.broadphase_pad,r)) continue;
                    c=hit;c.offset=el.global(hit.offset);
                }
                w.position=p+c.offset;
                if(last || c.actor) break;
                displacement=displacement-part;
            }
        };
        push(a,offset);push(b,offset*(-1.f));
        // Give a free partner the separation lost against a solid surface.
        float gap=limit-dot(a.position-b.position,n);
        if(gap>.0001f) {
            push(a,n*gap);
            gap=limit-dot(a.position-b.position,n);
            if(gap>.0001f) push(b,n*(-gap));
        }

    }
    void apply_choice(unsigned i,decision d) noexcept {
        auto &ball=balls[i];
        if(ball.respawn) return;
        if(d.kind==action::equip && d.value<4 &&
           (!d.value || (world.mods.bonus&ball_flag(d.value)))) ball.selected=d.value;
        if(d.kind==action::infuse && !world.goal.is_bonus && d.value<4 &&
           (world.result.bonus&bonus_bit_for(d.value)))
            activate_infuser(world,ball,events[i],d.value,true);
    }
    void after_movement(unsigned i,bool respawning) noexcept {
        // Co-op deviation: bonus falls remove only the fallen marble.
        if(events[i].shatter && world.goal.is_bonus) {
            out|=1u<<i;
            world.flow=phase::playing;
            events[i].cleared=false;
        }
        auto &ball=balls[i];
        if(!respawning || ball.respawn) return;
        // Co-op deviation: cancel in-flight halo and trail on respawn.
        ball.orbit_radius=marble_state{}.orbit_radius;
        ball.center_alpha=marble_state{}.center_alpha;
        ball.spark_alpha=marble_state{}.spark_alpha;
        ball.trail=ball.trail_ticks=0;
        ghost[i]=active & ~(1u<<i);
        for(unsigned j=0;j<N;++j) if(i!=j) ghost[j]|=1u<<i;
    }
    // Co-op deviation: resolve decisions once on the team clock, in slot order.
    void advance(std::span<const input_packet> pads,std::span<const point> movement={},
                 std::span<const decision> choices={}) noexcept {
        events={};
        if(!active) return;
        auto &w=world;
        auto &l=sim::level(*level,w);
        if(campaign::golf(w.goal.stage)) {
            auto choice=[&](unsigned i) {
                return i<choices.size() && (active&(1u<<i)) && choices[i].generation==generation?choices[i]:decision{};
            };
            if(choice(0).kind==action::end_run) {
                w.flow=phase::title;
                events[0].restarted=true;
                return;
            }
            ++w.tick;
            unsigned slot=w.golf.player;
            // Co-op deviation: either golfer may advance Stage Help and the
            // shared scorecards. Only the golfer whose turn it is plays a shot.
            bool shared=w.flow==phase::golf_card || w.flow==phase::golf_finish ||
                (w.flow==phase::playing && w.mods.elapsed && !w.skip_help);
            if(shared) {
                for(unsigned i=0;i<N;++i) if(alive(i) && i<pads.size() &&
                    (pads[i].pressed&(pad::cross|pad::circle|pad::triangle|pad::left|32))) {slot=i;break;}
                if(slot>=N || !alive(slot)) slot=std::countr_zero(active&~out);
            }
            input_packet pad{};
            if(slot<N && alive(slot) && slot<pads.size() && (shared || slot==w.golf.player))
                pad=pads[slot];
            TickEvents event{};
            golf_step(w,*level,pad,event,active&~out);
            // Co-op deviation: after an in-flight guest shot and its notice
            // finish, trim the departed slot from Golf standings and turns.
            if((active&~out)==1u && w.golf.players>1 && !w.golf.moving && !w.golf.notice) {
                w.golf.players=1;
                if(w.golf.player) {
                    w.golf.player=0;
                    if(w.flow==phase::playing) {
                        w.position=(w.golf.placed&1u)?w.golf.positions[0]:l.layout.tees[0];
                        w.velocity=(w.golf.placed&1u)?w.golf.velocities[0]:point{};
                    }
                }
            }
            for(unsigned i=0;i<N;++i) if(alive(i)) events[i]=event;
            // Co-op deviation: Golf has one active ball, as solo. Record 0
            // carries it across snapshots; the other records stay unused.
            balls[0].save(w);
            return;
        }
        balls[0].load(w);
        auto choice=[&](unsigned i) {
            return i<choices.size() && (active&(1u<<i)) && choices[i].generation==generation?choices[i]:decision{};
        };
        auto command=choice(0).kind;
        bool voluntary=w.flow==phase::playing;
        if(voluntary && (command==action::restart || command==action::end_run))
            w.flow=command==action::restart?phase::confirm:phase::quitting;
        if(w.flow!=phase::playing) {
            auto before=w.flow;
            input_packet press{};
            if(before==phase::confirm) {
                if(command==action::quit) press.released=pad::triangle;
                else if(voluntary || command==action::retry ||
                        (N>1 && choice(1).kind==action::retry)) press.released=pad::cross;
            } else if(before==phase::quitting) press.pressed=pad::cross;
            else if(auto target=prompt(w);target!=action::none)
                for(unsigned i=0;i<N;++i) if(choice(i).kind==target) {
                    if(target==action::world) press.released=pad::cross;
                    else press.pressed=pad::cross;
                    break;
                }
            sim::step(w,*level,press,events[0]);
            if(before==phase::game_over && events[0].shatter)
                for(unsigned i=1;i<N;++i) if(alive(i) && !balls[i].respawn) events[i].shatter=true;
            // Co-op deviation: normal par rewards remain, solo rankings do not.
            events[0].ranked=false;w.result.records={};w.result.rank=3;
            if(events[0].next_stage || (events[0].restarted && w.flow!=phase::title)) spawn(false,events[0].restarted);
            else {
                balls[0].save(w);
                cameras[0]=w;
                if(before==phase::complete && w.flow==phase::complete) {
                    // Co-op deviation: both marbles leave through their own beam.
                    for(unsigned i=1;i<N;++i) {
                        auto &v=balls[i];
                        cameras[i].yaw=wrap(cameras[i].yaw+2);
                        if(w.result.age>20 && w.result.age<=45 && w.result.scale>0) v.position.z+=5.5f;
                    }
                }
                if(before==phase::help || flyby(before)) {
                    for(unsigned i=1;i<N;++i) {
                        marble_state next=w,old=balls[i];
                        next.selected=old.selected;
                        next.entry_turbo=old.entry_turbo;
                        next.used=old.used;
                        balls[i].save(next);
                        cameras[i]=w;
                    }
                }
            }
            return;
        }
        ++w.tick;
        std::array<point,N> starts{};
        for(unsigned i=0;i<N;++i) if(alive(i)) starts[i]=balls[i].position;
        if(!advance_party<N>(w,*level,balls,cameras,events,pads,false,this,movement,choice)) return;
        // Co-op deviation: exhaustion hides the team. Shatter each visible
        // marble once while leaving the original loss cue on its source.
        if(w.flow==phase::game_over && w.energy.shattered)
            for(unsigned i=0;i<N;++i) if(alive(i) && !balls[i].respawn) events[i].shatter=true;
        if(w.flow==phase::playing) for(unsigned i=0;i<N;++i) if(alive(i))
            for(unsigned j=i+1;j<N;++j) if(alive(j)) collide(i,j,starts[i]-starts[j]);
        balls[0].load(w);
        static_cast<camera_state &>(w)=cameras[0];
        w.pulse.advance();advance_key_hud(w.goal);
        if(w.goal.is_bonus && (!w.ms || !(active & ~out))) w.flow=phase::complete;
        if(w.flow==phase::complete) {
            // Co-op deviation: clear freezes all marbles, including the player
            // who did not touch the last block. Leave one result and reward.
            for(auto &ball:balls) freeze(ball);
            events[0].cleared=true;
            freeze(w);
        }
    }
};
struct cooperative : input_policy {
    using state=party<players>;
    static constexpr auto disclosure=sunna::input_disclosure::shared;
    static constexpr unsigned input_contract=4;
    static bool valid_input(input_packet p) noexcept {return p.valid() && !p.cancel_swing;}
    [[=hoshino::pure, =hoshino::hot]]
    static void step(state &s,std::span<const input> pads,sunna::tick) noexcept {
        s.advance(pads);
        if(s.active) s.history[s.world.tick%8]=s.events;
    }
};

}
