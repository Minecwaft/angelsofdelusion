export module mojo.live;
import std;
import hoshino;
import nangong;
#ifdef MOJO_GAMEPADS
import nangong.gameinput;
#endif
import rio;
import rio.windows;
import mojo.audio;
import mojo.save;
import mojo.checkpoint;
import mojo.audio_assets;
import mojo.assets;
import mojo.input;
import miyu;
import mojo.coop;
import mojo.stage;
import mojo.online;
import sunna;
import norma;
import aria;
export import :audio;
export import :input;
export import :menu;

export namespace mojo::live {
// Co-op deviation: replay can revisit a contact before the authority confirms
// it. Keep independent delivery flags for sound and local motor output.
struct impact_history {
    static constexpr unsigned wall=audio::effects::count,floor=wall+1;
    struct entry {
        unsigned generation{},tick{};
        std::array<unsigned,sim::players> pairs{},motors{};
        std::array<std::bitset<floor+1>,sim::players> surface{};
        std::array<bool,sim::players> pulse{};
    };
    std::array<entry,32> seen{};
    template<class Play,class Rumble>
    // Impacts sound at the ball in the delivering pose, at most eight ticks after the contact.
    bool visit(unsigned gen,unsigned t,unsigned local,std::span<const sim::TickEvents> events,
               std::span<const sim::point> balls,Play play,Rumble rumble) noexcept {
        auto &h=seen[t%seen.size()];
        if(h.generation!=gen || h.tick!=t) h={gen,t};
        for(unsigned i=0;i<events.size();++i) {
            auto &e=events[i];
            if(e.impact_sound) {
                if(!audio::effects::contains(e.impact_sound)) return false;
                unsigned id=e.contact==26 ? wall : e.contact==27 ? floor : e.impact_sound-audio::effects::first;
                if(i==local && !h.pulse[i]) {rumble();h.pulse[i]=true;}
                if(!h.surface[i][id]) {
                    auto sent=play(e.impact_sound,i,i<balls.size()?balls[i]:sim::point{});
                    if(!sent) return false;
                    if(*sent) h.surface[i][id]=true;
                }
            }
            for(unsigned j=i+1;j<events.size();++j) {
                auto bit=1u<<j;
                if(!(e.pair_hits&bit)) continue;
                if((i==local || j==local) && !(h.motors[i]&bit)) {rumble();h.motors[i]|=bit;}
                if(!(h.pairs[i]&bit)) {
                    auto sent=play(cue::pair_hit,sim::players,sim::point{}); // HandleBallBallCollision, original Golf cue
                    if(!sent) return false;
                    if(*sent) h.pairs[i]|=bit;
                }
            }
        }
        return true;
    }
};
// Co-op deviation: the display owns the orbit, including analog rotation
// between network ticks. Corrected poses cannot rewind local camera input.
struct client_camera {
    float yaw{},pitch{},zoom{};
    bool initialized{};
    unsigned stage{};
    // Preserve TrackBall for gamepad play without shipping its history.
    sim::point follow{},prior{},last_position{};
    unsigned tick{},slot{};
    void enter(const sim::World &w,const sim::board &board) noexcept {
        auto n=w.goal.stage;
        yaw=board.stages[n].layout.yaw;
        // Each Golf hole starts from its own camera, as start() does solo.
        if(campaign::golf(n)) {
            auto &hole=board.stages[n].layout;
            pitch=hole.pitch;zoom=hole.zoom;
        } else if(!initialized || campaign::world(stage)!=campaign::world(n)) {
            auto &entry=board.stages[n-n%campaign::regular].layout;
            pitch=entry.pitch;zoom=entry.zoom;
        }
        stage=n;initialized=true;
        follow=prior=last_position=w.position;
        tick=w.tick;
    }
    void track(const sim::World &old,const sim::World &w,unsigned followed,bool reset) noexcept {
        if(reset || slot!=followed || w.hidden() || w.traveling() || w.flow!=sim::phase::playing ||
           old.flow!=w.flow || old.tick==w.tick || w.tick-tick>1) {
            prior=follow=last_position=w.position;
        } else if(tick!=w.tick) {
            sim::World local{};
            local.position=old.position;
            local.previous=last_position;
            local.follow=follow;
            sim::follow(local,local);
            last_position=old.position;
            prior=follow;
            follow=local.follow;
        }
        slot=followed;
        tick=w.tick;
    }
    void update(input_packet p,float ticks) noexcept {
        sim::World local{};
        local.yaw=yaw;local.pitch=pitch;local.zoom=zoom;
        sim::camera(local,p,std::clamp(ticks,0.f,4.f));
        yaw=local.yaw;pitch=local.pitch;zoom=local.zoom;
    }
    void display(sim::World &w,const sim::board &board,bool previous=false) const noexcept {
        using enum sim::phase;
        auto &layout=board.stages[w.goal.stage].layout;
        w.follow=previous?prior:follow;
        w.yaw=yaw;w.pitch=pitch;w.zoom=zoom;
        // Reconstruct the disc flyby from the shared phase and elapsed
        // actor ticks. The wire contains no camera angles or target.
        if(sim::flyby(w.flow) || w.flow==world_complete) {
            bool approach_view=w.flow==approach;
            float t=approach_view?w.blend:0.f;
            auto age=w.mods.actor_ticks-(approach_view?w.entry_ticks:0u);
            auto start=sim::wrap(layout.flyby_yaw+float(age%720)*.5f);
            w.yaw=sim::wrap(start+stage::shortest_arc(layout.yaw-start)*t);
            w.pitch=std::lerp(layout.flyby_pitch,pitch,t);
            w.zoom=std::lerp(layout.flyby_zoom,zoom,t);
            using namespace sim;
            w.follow=layout.flyby+(w.position+point{0,0,1.2f}-layout.flyby)*t;
        } else if(w.flow==complete) w.yaw=sim::wrap(yaw+2.f*(w.result.age%180));
    }
};
static_assert(sizeof(client_camera)<=64 && alignof(client_camera)<=64);
// Co-op deviation: the lobby owns one active session and drains a cancelled
// worker before opening another socket. Tests substitute a local endpoint.
template<class Session>
struct lobby_controller {
    unsigned directions{};
    std::unique_ptr<Session> net;
    std::unique_ptr<Session> retiring;
    std::optional<online::invite> previous_invite;
    void retire() noexcept {
        if(net) {net->cancel();retiring=std::move(net);}
    }
    void reap() noexcept {
        if(retiring && retiring->finished.load()) retiring.reset();
    }
    bool paste(room_ui &r,auto &clipboard) noexcept {
        std::array<wchar_t,online::invite::length+64> code{};
        auto n=clipboard.paste(code);
        if(!n) {r.error="Paste failed";return false;}
        auto decoded=online::invite::decode({code.data(),*n});
        if(!decoded) {r.error="Invalid invite";return false;}
        previous_invite=decoded;r.retryable=true;
        return true;
    }
    void lobby_input(input_packet p,menu &ui,input &controls,auto &window,
                     const sim::board &board,save::service &files,const save::best_times &best) {
        auto &r=ui.room;
        auto connect=[&] {
            if(!retiring) net=std::make_unique<Session>(board,r.owner?std::nullopt:previous_invite,false);
        };
        auto stick=sim::navigation(p);
        auto keys=p.pressed|(stick&~directions);directions=stick;
        bool shortcut=std::exchange(controls.paste_invite,false);
        auto clicked=std::exchange(r.clicked,{});
        auto transition=[&](lobby next) {
            r.show(next);
            controls.allow_paste=next==lobby::join;
            controls.layout.cancel_press();controls.reset_edges=true;
            if(r.browsing()) r.focus=lobby_layout(ui).navigate({});
        };
        if(ui.visible==page::slots) {
            ui.visible=page::closed;
            controls.layout.cancel_press();
            return;
        }
        if(ui.visible==page::notice) {
            r.error=ui.notice;ui.visible=page::closed;r.starting=false;
            controls.layout.cancel_press();
            return;
        }
        if(net) {
            auto state=net->state.load();
            if(state==online::status::running) {
                previous_invite.reset();transition(lobby::playing);return;
            }
            if(state==online::status::failed) {
                auto reason=net->error();retire();
                ui.dismiss_online();ui.load_stage=false;
                r.link=state;transition(r.owner?lobby::waiting:lobby::join);
                r.error=reason;r.focus={choice::retry};
                return;
            }
            if(state!=r.link) {
                if(state==online::status::connected && !r.owner) transition(lobby::admitted);
                r.status(state);
                if(state==online::status::connected) {
                    controls.layout.cancel_press();return;
                }
            }
        }
        if(ui.visible==page::busy || r.starting) return;
        if(ui.load_stage && net) {
            bool golf=r.selected.kind==choice::golf;
            auto w=sim::start(board,golf?campaign::count:0);
            w.golf_award=best.golf_award;w.unlocked=best.cleared;
            if(golf) {
                // Co-op deviation: Golf rooms start a two-player round directly,
                // without a campaign save or the local player-count screen.
                w.golf.players=2;
                w.flow=sim::phase::playing;
                ui.load_stage=false;
            } else ui.restore(w,board,best);
            w.skip_help=!ui.prefs.stage_help;
            // The solo player-count confirmation opens hole 1 with Stage Help.
            if(golf) w.mods.elapsed=w.skip_help || board.stages[w.goal.stage].help.empty()?0:300;
            r.starting=net->start(w);
            if(!r.starting) r.error="Start failed";
            return;
        }
        lobby_layout layout(ui);
        r.focus=layout.navigate(r.focus);
        if(keys&pad::vertical) {
            r.focus=layout.navigate(r.focus,keys&pad::up?-1:1);
            ui.cue=cue::move;controls.layout.cancel_press();return;
        }
        action a=clicked;
        if(keys&pad::circle) a={choice::back};
        else if(r.tabs() && (keys&pad::horizontal)) a={r.screen==lobby::host?choice::join:choice::host};
        else if(shortcut && r.screen==lobby::join) a={choice::paste};
        else if(keys&(pad::cross|pad::start)) a=r.focus;
        if(!layout.enabled(a)) {
            // A cancelled worker keeps its sockets until it has left the service loop.
            if(!net && (r.screen==lobby::connecting ||
               (r.screen==lobby::waiting && r.link!=online::status::failed)))
                connect();
            return;
        }
        ui.cue=cue::confirm;
        match(a.kind) {
        case choice::none => {}
        case choice::back => {
            retire();
            if(r.tabs()) {r.screen=lobby::off;return;}
            transition(r.owner?lobby::host:lobby::join);
            if(r.owner) r.focus=r.selected;
            r.link={};
        }
        case choice::host or choice::join => {
            ui.cue=cue::move;
            transition(a.kind==choice::host?lobby::host:lobby::join);
        }
        case choice::copy => {
            r.focus=a;
            controls.layout.cancel_press();
            auto code=net->offer().encode();
            r.copy_result(bool(window.copy({code.data(),code.size()})));
        }
        case choice::start => {
            r.focus=a;r.error={};
            if(r.selected.kind==choice::slot) {
                ui.slot=r.selected.slot;ui.op=save::action::load;
                ui.request(files,ui.op);
            } else if(r.selected.kind==choice::golf) {
                ui.load_stage=true;
            } else {ui.progress={1,1};ui.load_stage=true;}
        }
        case choice::fresh or choice::golf or choice::slot or choice::retry or choice::paste => {
            r.focus=a;
            r.owner=r.screen!=lobby::join;
            if(r.owner && a.kind!=choice::retry) r.selected=a;
            if(a.kind==choice::paste && !paste(r,window)) {controls.layout.cancel_press();return;}
            r.link=online::status::connecting;
            transition(r.owner?lobby::waiting:lobby::connecting);
            connect();
        }
        }
    }
};
struct connection : lobby_controller<online::session> {
    online::frame frame{};
    // Co-op deviation: keep prior poses to place recovered events at their
    // original tick when a snapshot is lost, never to delay current rendering.
    std::array<online::pose,online::settings.prediction_window> poses{};
    const online::pose &recover(const online::pose &s,unsigned t) noexcept {
        auto &p=poses[t%poses.size()];
        if(t==s.world.tick || p.generation!=s.generation || p.world.tick!=t) return s;
        p.history[t%8]=s.history[t%8];
        return p;
    }
    online::controls sent{},retry_input{};
    client_camera orbit{};
    sim::World confirmed{};
    unsigned generation{},tick{};
    bool in_game{};
    impact_history impacts{};
    std::array<sim::World,sim::players> other{},previous{};
    unsigned visible{},display_tick{},followed{};
    sunna::presentation_interval clock{};
    // Co-op deviation: distinguish repeated samples of moving poses from
    // accepted presents. Keep diagnostics internal to the presentation thread.
    struct timing {
        unsigned tick{},samples{},stalls{},repeated{},depth{};
        sunna::usec last{},longest{};
        float alpha{};
    } stats{};
    float sample(sunna::usec now,const sim::World &old,const sim::World &next) noexcept {
        float t=clock.alpha(now);
        if(stats.samples && now>stats.last) stats.longest=std::max(stats.longest,now-stats.last);
        if(confirmed.flow==sim::phase::playing && old.position!=next.position) {
            stats.repeated+=stats.tick==display_tick && stats.alpha==t;
            stats.stalls+=t==1.f;
        }
        ++stats.samples;stats.last=now;stats.tick=display_tick;stats.alpha=t;
        stats.depth=std::max(stats.depth,frame.count);
        return t;
    }
    // Co-op deviation: the camera, board and all marbles share the corrected
    // prediction interval. A personal menu never pauses world interpolation.
    unsigned present(const online::frame &f,sim::World &prev,sim::World &w,bool fresh) noexcept {
        using namespace sim;
        auto &a=f.confirmed;
        unsigned end=0;
        while(end<f.count) {
            auto &s=f.at(end+1);
            if(s.generation!=a.generation || s.world.flow!=a.world.flow || s.out!=a.out) break;
            ++end;
        }
        auto &s=f.at(end);
        unsigned focus=s.alive(f.slot) || !(s.active&~s.out) ? f.slot : std::countr_zero(s.active&~s.out);
        unsigned mask=s.active&~s.out&~(1u<<focus);
        auto &events=s.history[s.world.tick%8];
        bool contact=false;
        for(auto &e:events) contact|=e.pair_hits!=0;
        auto sample=[&](unsigned i,World &old,World &next,bool reset) {
            auto last_position=next.position,last_follow=next.follow;
            if(!end && display_tick!=s.world.tick) old=next;
            next=s.world;s.balls[i].load(next);
            static_cast<camera_state &>(next)=s.cameras[i];
            next.blend=s.world.blend;
            if(end) {
                auto &prior=f.at(end-1);
                old=prior.world;prior.balls[i].load(old);
                static_cast<camera_state &>(old)=prior.cameras[i];
                old.blend=prior.world.blend;
            }
            if((reset && !end) || events[i].relocated || events[i].shatter || old.hidden()!=next.hidden() ||
               old.travel!=next.travel || old.flow!=next.flow || squared(next.position-old.position)>10000)
                old=next;
            else if(!reset && !contact && display_tick+1==s.world.tick && squared(last_position-old.position)<4.f) {
                // Ease sub-two-unit corrections over one tick, never a collision.
                old.position=last_position;
                old.follow=last_follow;
            }
        };
        if(campaign::golf(s.world.goal.stage)) {
            auto prior_stage=w.goal.stage;
            if(end && !fresh) prev=f.at(end-1).world;
            else if(!fresh && display_tick!=s.world.tick) prev=w;
            w=s.world;
            if(fresh || events[0].relocated || prior_stage!=w.goal.stage) prev=w;
            visible=0;followed=f.slot;
        } else {
            sample(focus,prev,w,fresh || focus!=followed);
            for(unsigned i=0;i<players;++i) if(mask&(1u<<i))
                sample(i,previous[i],other[i],fresh || !(visible&(1u<<i)));
            visible=mask;followed=focus;
        }
        if(fresh) for(auto &p:poses) p.generation=0;
        display_tick=s.world.tick;
        clock=end==f.count?f.clock:sunna::presentation_interval{};
        return end;
    }
    void close(menu &ui,input &controls) {
        ui.dismiss_online();
        retire();previous_invite.reset();orbit={};sent=retry_input={};ui.room={};controls.allow_paste=false;queued={};
        controls.paste_invite=false;controls.reset_edges=true;
        ui.visible=page::closed;ui.load_stage=false;
        in_game=false;visible=generation=tick=display_tick=0;frame={};impacts={};clock={};stats={};
    }
    // Co-op deviation: menu state belongs to this display. Only final choices
    // are reliable messages. Keep the original generation under backpressure.
    sim::decision queued{};
    input_packet gameplay(input_packet p,menu &ui,const sim::World &w,save::service &files) {
        using enum sim::phase;
        using action=sim::action;
        auto &r=ui.room;
        bool golfing=campaign::golf(w.goal.stage);
        auto send=[&](action kind,unsigned value=0) {queued={generation,kind,value};};
        if(queued.kind!=action::none) return {};
        if(ui.visible!=page::closed) {
            if(r.owner && !golfing && ui.op==save::action::write &&
               (ui.visible==page::slots || ui.visible==page::confirm)) {
                auto host=frame.confirmed.world;
                frame.confirmed.balls[0].load(host);
                ui.checkpoint(host);
            }
            (void)ui.filter(p,w,files);
            return {};
        }
        if(r.local_menu) {
            auto stick=sim::navigation(p);
            p.pressed|=stick&~directions;directions=stick;
            if(p.pressed&pad::vertical) {r.row=(r.row+(p.pressed&pad::up?2:1))%3;ui.cue=cue::move;}
            if((p.pressed&pad::circle) || (p.released&pad::start)) r.local_menu=false;
            else if(p.pressed&pad::cross) {
                ui.cue=cue::confirm;
                if(!r.row) r.local_menu=false;
                if(r.row==1) ui.open_options();
                if(r.row==2) r.screen=lobby::off;
            }
            return {};
        }
        match(w.flow) {
        case playing => {
            if(p.released&pad::start) {
                directions=sim::navigation(p);
                if(r.owner) r.overlay=paused;
                else r.local_menu=true;
                r.row=r.cursor=0;
            } else if(!golfing && ((p.released&pad::triangle) || (p.pressed&pad::select)) && frame.confirmed.alive(frame.slot) && !w.respawn) {
                directions=sim::navigation(p);
                if(p.released&pad::triangle) {
                    r.overlay=ball_select;r.cursor=sim::next_ball(w.selected,w.mods.bonus,1);
                } else if(!w.goal.is_bonus) {r.overlay=infuser_select;r.cursor=0;}
            } else return p;
            return {};
        }
        case paused => {
            auto v=frame.confirmed.world;
            frame.confirmed.balls[0].load(v);
            v.flow=paused;v.selection=r.cursor;
            p=ui.filter(p,v,files);
            if(ui.visible!=page::closed) return {};
            if(p.direct && pause_menu::available(p.direct-1,true,golfing)) {
                if(r.cursor!=p.direct-1u) ui.cue=cue::move;
                r.cursor=p.direct-1;
            }
            if(p.pressed&pad::vertical) {
                r.cursor=pause_menu::next(r.cursor,p.pressed&pad::up,true,golfing);
                ui.cue=cue::move;
            }
            if(bool(p.released&pad::triangle) || bool(p.released&pad::start) || bool(p.released&pad::cross)) {
                ui.cue=cue::confirm;
                r.overlay=!(p.released&pad::cross)?playing:r.cursor==pause_menu::retry?confirm:r.cursor==pause_menu::quit?quitting:playing;
            }
            return {};
        }
        case confirm or quitting => {
            bool yes=w.flow==confirm?bool(p.released&pad::cross):bool(p.pressed&pad::cross);
            bool no=w.flow==confirm?bool(p.released&pad::triangle):bool(p.pressed&pad::circle);
            if(r.overlay!=playing) {
                if(no) {r.overlay=paused;ui.cue=cue::confirm;}
                if(yes) {send(w.flow==confirm?action::restart:action::end_run);r.overlay=playing;}
            } else if(yes) send(action::retry);
            else if(no && r.owner) send(action::quit);
            else if(!r.owner && (no || (p.released&pad::start))) {r.local_menu=true;r.row=0;}
            return {};
        }
        case ball_select or infuser_select => {
            // Co-op deviation: private selectors bypass the solo menu filter.
            auto stick=sim::navigation(p);
            p.pressed|=stick&~directions;
            directions=stick;
            auto result=sim::select_item(w,p);
            if(result.sound) ui.cue=result.sound;
            if(result.choice) send(w.flow==ball_select?action::equip:action::infuse,*result.choice);
            if(result.closed) r.overlay=playing;
            else r.cursor=result.cursor;
            return {};
        }
        case golf_card or golf_finish => return p;
        case complete or advance or quit or title or closing or retry_close or retry_open or opening or
             world_in or world_hold or world_out or world_skip or stage_in or stage_hold or approach or help or
             game_over or world_complete or game_complete or golf_setup => {}
        }
        auto target=sim::prompt(w);
        if(target!=action::none && (w.flow==world_hold?bool(p.released&(pad::cross|pad::start)):
            w.flow==help?bool((p.pressed&pad::cross)|(p.released&pad::start)):
            bool(p.pressed&(pad::cross|pad::start|(w.flow==stage_hold?pad::triangle:0))))) send(target);
        return {};
    }
};

}
