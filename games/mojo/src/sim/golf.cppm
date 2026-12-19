export module mojo.step:golf;
import std;
export import mojo.campaign;
import sunna;
import hoshino;
import norma;
import mojo.input;
import mojo.assets;
import mojo.stage;
import ibuki;

import :world;
import :physics;

export namespace mojo::sim {
inline void title_return(World &w,const board &b,TickEvents &e) noexcept {
    reset_world(w, b, 0);
    w.mods.bonus = golf_balls(w.golf_award);
    w.flow = phase::title;
    e.restarted = true;
}
inline void golf_turn(World &w, const board &b, TickEvents &e,unsigned active_players=0x0fu) noexcept {
    auto &g = w.golf;
    unsigned hole = w.goal.stage - campaign::count;
    unsigned eligible=active_players&((1u<<g.players)-1u);
    if(!eligible) return;
    unsigned best=std::countr_zero(eligible);
    for (unsigned p=best+1;p<g.players;++p) if(eligible&(1u<<p))
        if (g.strokes[p]<g.strokes[best] ||
            (g.strokes[p]==g.strokes[best] && g.total(p)<g.total(best)))
            best=p;
    for (unsigned i=0;i<g.players;++i) {
        g.player = (g.player+1)%g.players;
        if(!(eligible&(1u<<g.player))) continue;
        if (!g.scores[hole][g.player]) {
            w.position = (g.placed & (1u<<g.player)) ? g.positions[g.player] : level(b,w).layout.tees[0];
            g.tee = g.idle = g.moving = g.holed = g.penalty = 0;
            g.power = g.meter = 0;
            w.velocity = {};
            w.previous = w.follow = w.position;
            e.relocated = true;
            return;
        }
    }
    g.page = hole >= 9;
    if (hole+1 == campaign::holes) {
        g.player = 0;
        for (unsigned p=1;p<g.players;++p) if(eligible&(1u<<p))
            if (g.total(p)<g.total(g.player)) g.player=p;
        // A direct launch on a later hole must not count skipped holes
        // as zero-stroke scores for a permanent campaign unlock.
        auto tier = golf_award_tier(g,g.player);
        w.mods.award = tier>w.golf_award ? tier : 0;
        w.golf_award = std::max(tier,w.golf_award);
        w.flow = phase::golf_finish;
        return;
    }
    auto scores = g.scores;
    auto players = g.players;
    reset_world(w, b, w.goal.stage + 1);
    g.players = players;
    g.player = best;
    g.scores = scores;
    w.mods.elapsed = w.skip_help || level(b,w).help.empty() ? 0 : 300;
    if (hole == 8) w.flow = phase::golf_card;
    e.relocated = true;
}
// HandleBallBallCollision and HandleCollision use equal masses (5),
// restitution 0.5 and a per-pair latch for the contact cue.
inline void golf_pair(golf_round &g,unsigned p,unsigned q,TickEvents &e) noexcept {
    point d=g.positions[p]-g.positions[q];
    auto &cooldown=g.cooldown[4*p+q];
    auto distance=std::sqrt(squared(d));
    if (distance>2*radius) {
        if (cooldown) --cooldown;
        return;
    }
    point n=distance>0 ? d*(1/distance) : point{1,0,0};
    auto separation=n*(radius-.5f*distance);
    g.positions[p]=g.positions[p]+separation;
    g.positions[q]=g.positions[q]-separation;
    float approach=dot(g.velocities[p]-g.velocities[q],n);
    if (approach<0) {
        auto impulse=n*(-.75f*approach);
        g.velocities[p]=g.velocities[p]+impulse;
        g.velocities[q]=g.velocities[q]-impulse;
        if (!cooldown) e.impact_sound=cue::pair_hit;
        cooldown=21;
    }
}
inline void golf_contact(World &w,const stage::StageDefinition &course,unsigned p,TickEvents &e) noexcept {
    w.velocity.z -= .8f*ratio;
    w.position = w.position+w.velocity*ratio;
    contact hit;
    query(w.position,course.wall_contacts,26,hit);
    query(w.position,course.ground_contacts,27,hit);
    if (course.extra[0]) query(w.position,course.extra[0].contacts,28,hit);
    if (course.extra[1]) query(w.position,course.extra[1].contacts,23,hit);
    if (hit.actor == 23 && w.golf.moving) {
        w.golf.dropped |= 1u<<p;
        w.velocity = {};
    } else if (hit.actor == 28) {
        w.position = w.position + hit.offset;
        w.velocity = w.velocity-hit.normal*(2*dot(w.velocity,hit.normal));
        w.velocity.x *= .97f;
        w.velocity.y *= .97f;
        w.velocity.z *= .2f;
        if (std::abs(w.velocity.x)<.05f && std::abs(w.velocity.y)<.05f)
            w.velocity.x = w.velocity.y = 0;
        w.grounded = 1;
    } else {
        TickEvents contact_events{};
        respond(w,w,hit,contact_events);
        if (contact_events.impact_sound) {
            e.contact=contact_events.contact;
            e.impact=true;
            e.impact_sound=hit.actor == 26 ? cue::golf_wall : cue::golf_floor;
        }
    }
    if (w.position.z < -600) {
        w.position = w.golf.moving ? w.golf.lie[p] : course.layout.tees[w.golf.tee];
        w.velocity = {};
        if (p==w.golf.player) {
            w.golf.penalty = w.golf.moving;
            e.relocated = true;
        }
        e.sound = cue::fall;
    }
}
// GolfControls: pull the left stick back, then swing through -0.9.
// UpdateGolfLogic settles after fifteen consecutive quiet updates.
[[=hoshino::pure]] inline void golf_step(World &w,const board &b,input_packet pad,TickEvents &e,unsigned active_players=0x0fu) noexcept {
    auto &g = w.golf;
    constexpr unsigned cross=pad::cross, cancel=pad::circle, left=pad::left, right=pad::right, triangle=pad::triangle;
    if (w.flow == phase::golf_setup) {
        if (pad.pressed & (left|right)) {
            g.players = 1+(g.players+(pad.pressed&right ? 0 : 2))%4;
            e.sound = cue::move;
        }
        if (pad.pressed & cancel) w.flow = phase::title;
        if (pad.pressed & cross) {
            auto players = g.players;
            reset_world(w, b, campaign::count);
            w.mods.elapsed = w.skip_help || level(b,w).help.empty() ? 0 : 300;
            w.unlocked = 1;
            g.players = players;
            e.relocated = true;
            e.sound = cue::confirm;
        }
        return;
    }
    if (w.flow == phase::golf_finish || w.flow == phase::golf_card) {
        if (pad.pressed & (left|right)) g.page = (pad.pressed & right)!=0;
        if (pad.pressed & (cross|cancel|triangle|8)) {
            if (w.flow == phase::golf_finish) {
                if (w.mods.award && !w.selection) w.selection=1;
                else title_return(w,b,e);
            }
            else w.flow = phase::playing;
        }
        return;
    }
    if (w.mods.elapsed) {
        if (w.skip_help) w.mods.elapsed=0;
        else {
            --w.mods.elapsed;
            if (pad.pressed & (cross|8)) w.mods.elapsed=0;
            return;
        }
    }
    // PC deviation: leaving a mouse charge never generates the forward stroke.
    if (pad.cancel_swing) g.power=g.meter=0;
    if (pad.pressed & pad::start) g.paused ^= 1;
    if (g.paused) {
        if (pad.pressed & cancel) title_return(w,b,e);
        else if (pad.pressed & cross) g.paused = 0;
        return;
    }
    if (g.notice) {
        if (!--g.notice) golf_turn(w,b,e,active_players);
        return;
    }
    // Co-op deviation: when a golfer leaves between shots, skip their turn;
    // an already moving ball and its settling notice still complete normally.
    if(!g.moving && !(active_players&(1u<<g.player))) {
        golf_turn(w,b,e,active_players);
        return;
    }
    unsigned hole = w.goal.stage-campaign::count;
    if (pad.pressed & triangle) {
        w.flow = phase::golf_card;
        g.page = hole>=9;
        return;
    }
    auto &course = level(b,w);
    auto &layout = course.layout;
    camera(w,pad);
    auto bit = 1u<<g.player;
    if (!(g.placed & bit)) {
        if (pad.pressed & (left|right)) {
            g.tee = (g.tee+(pad.pressed&right ? 1 : 2))%3;
            e.sound = pad.pressed&right ? cue::tee_right : cue::tee_left;
        }
        // GolfControls changes XY only. The ball drops onto the tee
        // under normal contact resolution while selection is open.
        w.position.x = layout.tees[g.tee].x;
        w.position.y = layout.tees[g.tee].y;
        if (pad.pressed & cross) {
            g.positions[g.player] = w.position;
            g.placed |= bit;
            e.sound = cue::tee_set;
        }
    } else if (!g.moving) {
        float x=axis(pad.axes[0]), y=axis(pad.axes[1]);
        float angle = x || y ? degrees(-y,x) : 0;
        g.aim = y<0 ? std::clamp(1.f-angle/180.f,0.f,1.f) : .5f;
        if (angle < -70 && angle > -130 && g.power < 7.5f) {
            g.power = std::min(7.5f,g.power < .4f ? .4f : g.power+.02f);
            g.meter += .256f;
        } else if (!angle) {
            g.power = std::max(0.f,g.power-.02f);
            g.meter = std::max(0.f,g.meter-.256f);
        }
        if (g.power > .4f && y < -.9f) {
            e.play(g.power < 2.5f ? cue::swing_soft : g.power < 5 ? cue::swing_mid : cue::swing_hard);
            g.positions[g.player] = w.position;
            g.lie = g.positions;
            w.velocity = direction(angle-w.yaw)*(g.power*ratio*(20.7f*ratio));
            g.power = g.meter = 0;
            g.moving = 1;
            g.idle = 0;
        }
    }
    // Resolve all live balls against the same terrain. The active ball
    // owns the camera and the world transform between ticks.
    g.positions[g.player]=w.position;
    g.velocities[g.player]=w.velocity;
    auto live = [&](unsigned p) {
        return (p==g.player || (g.placed & (1u<<p))) && !g.scores[hole][p] && !(g.dropped & (1u<<p));
    };
    for (unsigned p=0;p<g.players;++p) {
        if (!live(p) || (p!=g.player && !g.moving)) continue;
        w.position=g.positions[p];
        w.velocity=g.velocities[p];
        w.grounded=(g.supported>>p)&1;
        golf_contact(w,course,p,e);
        g.positions[p]=w.position;
        g.velocities[p]=w.velocity;
        g.supported=(g.supported & ~(1u<<p)) | (unsigned(w.grounded)<<p);
    }
    bool moving=false;
    if (g.moving) {
        for (unsigned p=0;p<g.players;++p) {
            if (!live(p)) continue;
            for (unsigned q=p+1;q<g.players;++q)
                if (live(q)) golf_pair(g,p,q,e);
            auto v=g.velocities[p];
            moving |= std::abs(v.x)>.15f || std::abs(v.y)>.15f || !(g.supported & (1u<<p));
        }
    }
    w.position=g.positions[g.player];
    w.velocity=g.velocities[g.player];
    w.grounded=(g.supported>>g.player)&1;
    g.holed=(g.dropped & bit)!=0;
    follow(w,w);
    w.speed = std::sqrt(squared(w.velocity));
    roll(w,w.velocity,false);
    if (!g.moving) return;
    if (moving && !g.penalty) {
        g.idle = 0;
        return;
    }
    if (!g.holed && !g.penalty && ++g.idle < 15) return;
    g.moving = 0;
    w.velocity = {};
    g.positions[g.player] = w.position;
    auto &strokes = g.strokes[g.player];
    strokes = std::min(10u,strokes+1+g.penalty);
    for (unsigned p=0; p < g.velocities.size() && p < g.players; ++p) {
        g.velocities[p]={};
        if (p!=g.player && (g.dropped & (1u<<p))) {
            g.scores[hole][p]=static_cast<unsigned char>(g.strokes[p]);
            e.sound=cue::hole_in;
        }
    }
    g.dropped=0;
    if (g.holed || strokes == 10) {
        g.scores[hole][g.player] = static_cast<unsigned char>(strokes);
        if (g.holed) e.sound = cue::hole_in;
        g.notice = !g.holed ? 101 : strokes == 1 ? 81 : 0;
    }
    if (!g.notice) golf_turn(w,b,e,active_players);
}
}
