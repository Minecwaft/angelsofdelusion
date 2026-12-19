export module mojo.step;
import std;
export import mojo.campaign;
import sunna;
import hoshino;
import norma;
import mojo.input;
import mojo.assets;
import mojo.stage;
import ibuki;

export import :world;
export import :physics;
export import :golf;

namespace mojo::sim {
// Unlike the first-edge test in HandleCollisions, measure distance to the
// whole cell. A triangle diagonal must never win over the adjacent face.
inline point cell_delta(point p, const CollisionGeometry &mesh) noexcept {
    point best{};
    float limit = std::numeric_limits<float>::infinity();
    for (auto &f : mesh.faces) {
        float d = dot(p, f.normal) + f.distance;
        if (d*d >= limit) continue;
        bool positive = false, negative = false;
        for (unsigned i = 0; i < 3; ++i) {
            auto a = f.corners[i], edge = f.corners[(i+1)%3] - a;
            auto v = p - a;
            float side = dot(ibuki::cross(edge, v), f.normal);
            positive |= side > 0;
            negative |= side < 0;
            float len = squared(edge);
            if (len == 0) continue;
            auto delta = v - edge * std::clamp(dot(v,edge)/len, 0.f, 1.f);
            float ds = squared(delta);
            if (ds < limit) {
                best = delta;
                limit = ds;
            }
        }
        if (!(positive && negative)) {
            best = f.normal * d;
            limit = d*d;
        }
    }
    return best;
}

// PC deviation from HandleBallCollisionResponse 250560: sweep to the nearest supporting plane.
// Rounded edges and corners can require multiple advances.
inline void sweep_cell(point from, point to, const CollisionGeometry &mesh, unsigned actor, float ball_radius,
                       float &first, contact &hit) noexcept {
    auto travel = to - from;
    if (squared(to - mesh.center) > 3.f * (mesh.radius_squared + squared(travel) + ball_radius*ball_radius))
        return;
    float t = 0;
    for (unsigned i = 0; i < 12 && t <= 1 && t < first; ++i) {
        auto delta = cell_delta(from + travel*t, mesh);
        float distance = std::sqrt(squared(delta));
        if (distance == 0) return;
        auto normal = delta * (1.f/distance);
        float closing = -dot(travel,normal);
        if (closing <= 0) return;
        float gap = distance - ball_radius;
        if (gap <= .0001f) {
            // Remove only inward travel after contact. Keep tangential movement
            // across block tops and let respond apply the original bounce once.
            first = t;
            hit = {normal * (closing * (1.f-t) - gap), normal, 0, actor};
            return;
        }
        t += gap / closing;
    }
}
}

export namespace mojo::sim {
inline void dispose(board_state &w,const stage::StageDefinition &stage_data,TickEvents &e) noexcept {
    // DrawBlockActorModel 275a20 and DisposeBlockActor 275d00. The original
    // changes game state while drawing. Advance once per fixed tick on PC.
    auto &elements = stage_data.layout.elements;
    w.broken.for_each([&](unsigned slot) noexcept {
        auto &frame = w.breaking[slot];
        auto k = elements[slot].kind;
        unsigned color = is_block_kind(k) ? stage::traits_of(k).color : 0u;
        if (frame && ++frame == dispose_frame(color)) {
            frame = 0;
            if (!is_block_kind(k))
                return;
            auto &g = w.goal;
            --g.count[color];
            // UpdateHealthMeter 260490 returns gIceAddition to the meter for each ice block.
            if (color == ice)
                w.energy.spent = std::saturating_sub(w.energy.spent, stage_data.layout.ice_addition);
            bool colored = g.count[red] || g.count[green] || g.count[blue] || g.count[yellow];
            if (!colored && !g.final_blocks) {
                g.final_blocks = true;
                e.final_blocks = true;
            }
            if (!colored && !g.count[ice]) {
                g.bonus_cleared = g.is_bonus;
                e.cleared = true;
                w.flow = phase::complete;
            }
        }
    });
}
inline bool query_stage(const stage::StageDefinition &stage_data,const board_state &w,point p,float radius,
                        contact &nearest,unsigned &riding) noexcept {
    query(p,stage_data.wall_contacts,26,nearest,0,radius);
    bool floor=query(p,stage_data.ground_contacts,27,nearest,0,radius);
    if(stage_data.extra[0]) floor|=query(p,stage_data.extra[0].contacts,27,nearest,0,radius);
    for(unsigned i=0;i<stage_data.layout.platforms.size();++i) {
        auto &terrain=stage_data.extra[stage_data.layout.platforms[i].model];
        if(query(p-w.lifts[i].position,terrain.contacts,27,nearest,1000,radius)) {
            floor=true;
            riding=i+1;
        }
    }
    return floor;
}
inline void activate_infuser(board_state &board,marble_state &m,TickEvents &e,unsigned color,bool consume) noexcept {
    if(m.effective_color()==color) return;
    m.pending_color=color;
    m.color_changing=true;
    m.color_phase=0;
    // SelectBonusInfuserControls 276da4 bypasses the star channel.
    if(consume) {
        e.play(infuser_pickup_cue(color),true);
        board.result.bonus &= ~bonus_bit_for(color);
    } else e.infuser_sound=infuser_pickup_cue(color);
}
// Solo checks target crossing on this frame. A team also catches a missed crossing
// after a restore, and charges Drain just once regardless of the number of carriers.
template<bool Team>
inline bool advance_clock(board_state &w,const stage::StageLayout &layout,TickEvents &e,bool drain) noexcept {
    if(w.goal.is_bonus) {
        w.ms=std::saturating_sub(w.ms,increment);
        return false;
    }
    const unsigned before=w.ms;
    w.ms+=increment;
    if(layout.target && !w.goal.target_missed && w.ms>layout.target*1000 &&
       (Team || before<=layout.target*1000)) {
        w.goal.target_missed=true;
        e.target_sound=true;
    }
    return w.energy.drain(increment*(drain?2:1));
}
inline void advance_platforms(board_state &w,const stage::StageLayout &layout) noexcept {
    for(unsigned k=0;k<layout.platforms.size();++k) advance_platform(w.lifts[k],layout.platforms[k]);
}
inline void freeze(marble_state &m) noexcept {
    m.origin_z=m.position.z;
    m.velocity={};
}

// Co-op deviation: solo advances actors and clocks inside movement. The team
// advances them once outside this kernel so adding a marble cannot speed them up.
template<bool team>
[[=hoshino::pure]] inline void move_marble(board_state &w, marble_state &m, camera_state &view,const board &b,input_packet pad,TickEvents &e,bool entering,const point *movement=nullptr) noexcept {
    auto &stage_data = level(b, w);
    auto &layout = stage_data.layout;
    if (m.respawn) {
        if (!team) w.ms += increment;
        if (!--m.respawn) {
            m.position = layout.initial;
            m.color = m.pending_color = red;
            m.color_changing = false;
            m.color_phase = 0;
            m.roll = marble_state{}.roll;
            view.previous = view.follow = m.position;
            m.velocity = {};
            m.grounded = 0;
            m.speed = 0;
            m.riding = 0;
            e.relocated = true;
        }
        return;
    }
    bool time_up = false, exhausted = false;
    if (!entering) {
        if constexpr (!team) {
            exhausted=advance_clock<false>(w,layout,e,m.active==effect::drain);
            time_up=w.goal.is_bonus && !w.ms;
        }
        if (!m.traveling()) {
            if (m.diode_phase) {
                // DrawBallActor modes 6 and 7 shrink, step two cells, then grow.
                if (m.diode_phase == 1) {
                    m.size *= .9f;
                    if (m.size <= .6f) {
                        auto &cell = layout.elements[m.diode-1];
                        m.position = m.position-entry_normal(cell)*100.f;
                        m.diode_phase = 2;
                        e.relocated = true;
                    }
                } else {
                    m.size = std::min(1.f,m.size+.05f/.7f);
                    if (m.size==1.f) {
                        m.diode_phase = 0;
                        m.diode = 0;
                    }
                }
                return;
            }
            if (m.active==effect::shrink) {
                if (m.size>.6f) m.size *= .9f;
            } else
                m.size = std::min(1.f,m.size+.05f/.7f);
            if constexpr (!team) advance_platforms(w,layout);
            for (unsigned i=0;i<layout.platforms.size();++i) {
                if (m.riding == i+1)
                    m.position = m.position+w.lifts[i].delta;
            }
            // Steering reads the prior camera and brake latch before power actions.
            if (w.tick-1 < b.recording.size()) {
                auto frame=b.recording[w.tick-1];
                pad.held=frame.held;
                steer(m.velocity,frame.x,frame.y,view.yaw,m.heading);
                m.velocity.z=std::max(-30.f,m.velocity.z);
            } else if (!m.braking) {
                float effect_yaw=m.active==effect::reverse ? 180.f :
                    m.active==effect::wobble ? 35.f*direction(float(w.tick%360)*6).y : 0.f;
                // Co-op deviation: the client resolves camera-relative input.
                // Reverse and wobble still belong to authoritative physics.
                if(movement) steer(m.velocity,movement->x,movement->y,effect_yaw,m.heading);
                else control(m.velocity,pad,view.yaw+effect_yaw,m.heading);
            }
            if (m.active==effect::slow) {
                m.velocity.x *= .94f;
                m.velocity.y *= .94f;
            }
            if(!movement) {
                follow(m,view);
                camera(view,pad);
            }
            powers(w,m, pad, e);
        } else if (m.travel==World::transit::arriving) {
            follow(m,view);
        }
    } else
        view.previous = m.position;
    // Arrival restores the actor before OyControls restores steering.
    const point move_start = m.position;
    if (m.travel != World::transit::departing) {
        m.velocity.z += (m.grounded ? -.8f : -1.2f) * ratio;
        // MoveBallActor calls UpdateAttractors after controls and gravity.
        if (!entering && b.recording.empty()) for (auto i:layout.actors) {
            auto &elem=layout.elements[i];
            if (!stage::enemy_kind(elem.kind))
                field(w,m,elem.center,elem.kind_enum()==stage::element_kind::attractor ? layout.attraction : layout.repulsion);
        }
        m.position = m.position + m.velocity * ratio;
        if (m.position.z < -600.f) {
            // MoveBallActor enters the same destruction mode as death cells.
            e.fell = true;
            shatter(w,m,layout,e);
            return;
        }
    }
    // HandleObjectCollisions checks enemies before transporters.
    if (!entering && m.travel!=World::transit::departing) for (auto i:layout.actors) {
        if (stage::enemy_kind(layout.elements[i].kind) && !w.broken.test(i)) {
            enemy_contact(w,m,layout,i,e);
            if (m.respawn) return;
        }
    }
    bool arriving = m.travel == World::transit::arriving;
    bool transporting = transport_step(m,view, stage_data.layout, e) && !arriving;
    float ball_radius = m.active==effect::shrink ? radius*.6f : radius;
    contact nearest;
    float first_cell = std::numeric_limits<float>::infinity();
    nearest.distance = ball_radius;
    m.riding=0;
    bool floor_hit=!transporting && query_stage(stage_data,w,m.position,ball_radius,nearest,m.riding);
    auto &elements = stage_data.layout.elements;
    if (!team) dispose(w,stage_data,e);
    // Skip same-tick hazards and diodes on clear. Resolve the existing floor or
    // wall contact before anchoring the completion beam at the corrected height.
    for (unsigned slot = 0; !transporting && !e.cleared && slot < elements.size(); ++slot) {
        auto &elem = elements[slot];
        if (w.broken.test(slot))
            continue;
        auto trait = stage::traits_of(elem.kind_enum());
        if (!trait.actor_type || trait.actor_type == 32)
            continue;
        auto &geom = trait.collision_rsid == 3015 ? b.block : b.wall;
        using style = stage::render_style;
        const bool breaks = trait.render == style::block &&
            (trait.color == m.color || w.goal.final_blocks ||
             (trait.color != ice && (m.active == effect::spectrum || w.has(m,0x200))));
        contact local;
        local.distance = nearest.distance;
        auto position = elem.local(m.position - elem.center);
        if (trait.render == style::block && !breaks && !e.relocated) {
            sweep_cell(elem.local(move_start - elem.center), position,
                       geom, trait.actor_type, ball_radius, first_cell, local);
            if (!local.actor) continue;
        } else if (!query(position, geom, trait.actor_type, local, trait.broadphase_pad,ball_radius))
            continue;
        match (trait.render) {
            case style::pickup => {
                pickup(w,m,layout,slot,e);
                if (m.respawn) return;
                continue;
            }
            case style::diode => {
                if (m.diode == slot+1) continue;
                if (open_side(elem,elem.global(local.normal))) {
                    m.diode = slot+1;
                    m.diode_phase = 1;
                    e.play(cue::diode);
                    return;
                }
            }
            case style::award if (open_side(elem,elem.global(local.normal))) => {
                remove(w,slot,e,trait.cue);
                w.energy.spent = std::saturating_sub(w.energy.spent,layout.ice_addition);
                continue;
            }
            case style::infuser => {
                // AddStarActor / BreakBlockActor 2739cc: persistent pass-through color pickup.
                activate_infuser(w,m,e,trait.color,false);
                continue;
            }
            case style::key or style::lock => {
                // BreakBlockActor 274ce0: Yellow Mojo required for keys and locks; actor 5 pulses container.
                const bool is_key = trait.render == style::key;
                if (m.color != yellow) {
                    local.cue = cue::need_yellow;
                    local.block = slot;
                    local.actor = 5;
                } else if (is_key && !w.goal.held_key) {
                    w.goal.held_key = true;
                    w.broken.set(slot);
                    w.breaking[slot] = 1;
                    w.goal.key_hud_mode = 1;
                    w.goal.key_hud_t = 0.f;
                    e.destroyed.set(slot);
                    e.play(cue::key_get);
                    continue;
                } else if (is_key) {
                    local.cue = cue::has_key;
                    local.block = slot;
                    local.actor = 5;
                    w.goal.key_pulse_rate = .3f;
                } else if (w.goal.held_key) {
                    w.goal.held_key = false;
                    w.broken.set(slot);
                    w.breaking[slot] = 1;
                    w.goal.key_hud_mode = 3;
                    w.goal.key_hud_t = 0.f;
                    e.destroyed.set(slot);
                    e.play(cue::lock_open);
                    continue;
                } else {
                    local.cue = cue::need_key;
                    local.block = slot;
                    local.actor = 5;
                }
            }
            case style::block => {
                // BreakBlockActor: a block of the marble's color, or any block after the last
                // colored one, breaks without a collision response.
                unsigned color = trait.color;
                if (breaks) {
                    w.broken.set(slot);
                    w.breaking[slot] = 1;
                    e.destroyed.set(slot);
                    continue;
                }
                local.cue = bump_cue[color];
                local.block = slot;
            }
            case _ => {}
        }
        nearest = local;
        nearest.center_z = elem.center.z;
        nearest.normal = elem.global(local.normal);
        nearest.offset = elem.global(local.offset);
    }
    if (!transporting) respond(w,m, nearest, e, floor_hit);
    // Co-op deviation: remote surface hits stay at contact through later movement.
    // The block draw callbacks run after the update that set the pulse.
    if (!team) w.pulse.advance();
    advance_color_fx(m);
    if (!team) advance_key_hud(w.goal);
    roll(m, m.velocity, !entering && ((pad.held | pad.pressed) & pad::circle));
    if (time_up && w.flow == phase::playing) {
        e.cleared = true;
        w.flow = phase::complete;
    }
    if (e.cleared) freeze(m);
    if (exhausted && w.flow == phase::playing)
        w.flow = phase::game_over;
    if (!team && entering && flyby(w.flow))
        advance_entry(w,m,view, stage_data, w.flow == phase::world_hold ? pad.released : pad.pressed, e);
}

template<unsigned N> struct party;
// One movement pass, then one pursuit pass. Solo uses the bases of World directly.
// Teams share platforms and disposal before movement, including on respawn ticks.
template<unsigned N>
[[=hoshino::pure]] inline bool advance_party(board_state &w,const board &b,
    std::span<marble_state,N> balls,std::span<camera_state,N> cameras,std::span<TickEvents,N> events,
    std::span<const input_packet> pads,bool entering,party<N> *group,
    std::span<const point> movement,auto choice) noexcept {
    constexpr bool team=N>1;
    auto &stage_data=level(b,w);
    auto &layout=stage_data.layout;
    ++w.mods.actor_ticks;
    if constexpr(team) {
        bool drain=false;
        for(unsigned i=0;i<N;++i) if(group->alive(i)) drain|=balls[i].active==effect::drain;
        if(advance_clock<true>(w,layout,events[0],drain)) {
            w.flow=phase::game_over;
            return false;
        }
        advance_platforms(w,layout);
        dispose(w,stage_data,events[0]);
    }
    for(unsigned i=0;i<N;++i) {
        auto &ball=balls[i];
        if constexpr(team) {
            if(w.flow!=phase::playing) break;
            if(!group->alive(i) || events[i].shatter) continue;
            group->apply_choice(i,choice(i));
        }
        const bool respawning=ball.respawn!=0;
        move_marble<team>(w,ball,cameras[i],b,pads[i],events[i],entering,
                          movement.empty()?nullptr:&movement[i]);
        update_turbo_trail(ball,events[i]);
        if constexpr(team) group->after_movement(i,respawning);
    }
    if(entering || (team && w.flow!=phase::playing)) return true;
    unsigned active=1;
    if constexpr(team) active=group->active & ~group->out;
    for(auto k:layout.actors)
        if(stage::enemy_kind(layout.elements[k].kind) && !w.broken.test(k))
            advance_enemy(w,layout,k,balls,active);
    return true;
}

[[=hoshino::pure, = hoshino::hot]] inline void step(World &w, const board &b, input_packet pad, TickEvents &e) noexcept {
    e = {};
    ++w.tick;
    w.prior = pad.held;
    constexpr unsigned select_btn=pad::select, cross=pad::cross, circle=pad::circle, triangle=pad::triangle,
                       menu=pad::start, up=pad::up, down=pad::down;
    // File and preference overlays consume input outside the deterministic step.
    if (w.flow == phase::golf_setup || campaign::golf(w.goal.stage)) {
        golf_step(w,b,pad,e);
        return;
    }
    match (w.flow) {
        case phase::title => {
            if (w.mods.elapsed) {
                --w.mods.elapsed;
                return;
            }
            // Co-op deviation: insert Online Co-op after Single Player in TitleScreenControls 25eb00.
            if (pad.pressed & (32 | 128)) {
                unsigned options = w.unlocked ? 5 : 4;
                w.selection = (w.selection + ((pad.pressed & pad::right) ? 1 : options-1)) % options;
                e.sound = cue::move;
            } else if ((pad.pressed & (cross | menu)) && w.selection == 4 && w.unlocked) {
                w.flow = phase::golf_setup;
                w.golf = {};
                e.sound = cue::confirm;
            } else if ((pad.pressed & (cross | menu)) && !w.selection) {
                w.flow = phase::closing;
                e.sound = cue::confirm;
            } else if (pad.pressed & circle)
                w.flow = phase::quit;
            return;
        }
        case phase::closing => {
            w.blend += .025f;
            if (w.blend > 1)
                enter(w, b);
            return;
        }
        case phase::retry_close => {
            // DrawTransition sets gChangeStage on the fully black frame.
            // The following UpdateGameLogic loads the level before drawing.
            if (w.blend < 1) {
                w.blend = std::min(1.f, w.blend + .025f);
                return;
            }
            auto spent = w.energy.entry_spent;
            auto turbo = w.entry_turbo;
            auto pitch = w.pitch, zoom = w.zoom;
            enter(w, b);
            if (w.goal.stage) {
                w.entry_pitch = pitch;
                w.entry_zoom = zoom;
            }
            w.flow = phase::retry_open;
            w.blend -= .025f;
            w.energy.spent = w.energy.entry_spent = spent;
            w.used = w.entry_turbo = turbo;
            e.restarted = true;
            return;
        }
        case phase::quitting => {
            if (pad.pressed & circle)
                w.flow = phase::paused;
            else if (pad.pressed & cross) {
                auto records = w.goal.stage ? std::array<unsigned, 3>{} : w.result.records;
                title_return(w,b,e);
                w.result.records = records;
            }
            return;
        }
        case phase::paused => {
            if(pad.direct && pad.direct<=pause_menu::count) {
                if(w.selection!=pad.direct-1u) e.sound=cue::move;
                w.selection=pad.direct-1;
            }
            if (pad.pressed & (up | down))
                e.sound = cue::move;
            else if (pad.released == cross || pad.released == menu || pad.released == triangle)
                e.sound = cue::confirm;
            if (pad.pressed & up)
                w.selection = pause_menu::next(w.selection,true,false);
            if (pad.pressed & down)
                w.selection = pause_menu::next(w.selection,false,false);
            if (pad.released == triangle || pad.released == menu || (pad.released == cross && w.selection == 0))
                w.flow = phase::playing;
            else if (pad.released == cross) {
                if (w.selection == pause_menu::retry)
                    w.flow = phase::confirm;
                if (w.selection == pause_menu::quit)
                    w.flow = phase::quitting;
            }
            return;
        }
        case phase::game_over => {
            // MoveBallActor sees the loss flag on the next actor update.
            if (!w.energy.shattered) {
                w.energy.shattered = 1;
                e.shatter = true;
                e.sound = cue::shatter;
            } else
                w.velocity = {};
            // UpdateScreenParameters 25ae20 runs UpdateTimer before the overlay.
            w.ms += increment;
            if (w.energy.animate())
                w.flow = phase::confirm;
            return;
        }
        case phase::confirm => {
            // PS2_ReadController 226bdc stores held and changed. Both retry
            // callbacks test the exact released mask in YesNoRetryOverlayControls.
            if (pad.released == cross) {
                w.energy.spent = w.energy.entry_spent;
                w.used = w.entry_turbo;
                w.flow = phase::retry_close;
                w.blend = .025f;
                e.sound = cue::confirm;
            } else if (pad.released == triangle && w.energy.spent == w.energy.limit) {
                // OnConfirmRetry 25d8f0 declines to world zero. The title wipe
                // and control-file playback still need the full title route.
                auto records = w.goal.stage ? std::array<unsigned, 3>{} : w.result.records;
                title_return(w,b,e);
                w.result.records = records;
                e.sound = cue::portal;
            } else if (pad.released == triangle) {
                w.flow = phase::paused;
                w.selection = 0;
                e.sound = cue::confirm;
            }
            return;
        }
        case phase::ball_select or phase::infuser_select => {
            auto r=select_item(w,pad);
            e.sound=r.sound;
            if(w.flow==phase::ball_select) {
                w.selection=r.cursor;
                if(r.choice) w.selected=*r.choice;
            } else {
                w.goal.bonus_cursor=r.cursor;
                if(r.choice) activate_infuser(w,w,e,*r.choice,true);
            }
            if(r.closed) w.flow=phase::playing;
            return;
        }
        case phase::game_complete => {
            // DrawGameCompleteTransition waits 150 half-rate units before the wipe.
            if (++w.mods.elapsed >= 340) {
                title_return(w,b,e);
                w.unlocked = 1;
                w.mods.elapsed = 40;
            }
            return;
        }
        case phase::world_complete => {
            ++w.mods.elapsed;
            if (w.mods.award && w.mods.elapsed <= 200 && (pad.pressed & (cross|menu))) {
                w.mods.elapsed = 200;
            } else if (w.mods.elapsed >= (w.mods.award ? 400u : 200u) || (pad.pressed & (cross|menu))) {
                w.mods.award = 0;
                w.mods.elapsed = 0;
                w.flow = phase::opening;
            }
            return;
        }
        case phase::complete => {
            auto &stage_layout = level(b, w).layout;
            finish(w, e, stage_layout.target * 1000, stage_layout.infuser_award_order);
            if (w.flow == phase::advance && w.goal.stage+1u == campaign::count) {
                w.mods.elapsed = 0;
                w.flow = phase::game_complete;
                return;
            }
            if (w.flow == phase::advance && w.goal.stage + 1u < b.stages.size()) {
                // DrawTransition 25e090 sets gChangeStage on the black frame. The next stage keeps
                // health, turbo and earned bonus infusers, and opens through the stage card as a retry does.
                auto energy = w.energy;
                auto turbo = w.used;
                auto next = w.goal.stage + 1u;
                auto pitch = w.pitch, zoom = w.zoom;
                bool new_world = campaign::number(next)==1;
                if (new_world) e.play(award_ball(w));
                auto award = w.mods.award;
                if (!w.goal.is_bonus) {
                    w.mods.total_ms += w.ms;
                    w.mods.world_ms += w.ms;
                }
                w.goal.stage = static_cast<unsigned char>(next);
                enter(w, b);
                w.result.records = {};
                w.entry_pitch = pitch;
                w.entry_zoom = zoom;
                if (new_world) {
                    w.entry_pitch = level(b,w).layout.pitch;
                    w.entry_zoom = level(b,w).layout.zoom;
                    w.mods.award = award;
                    w.mods.world_ms = 0;
                    w.flow = phase::world_complete;
                    w.result.bonus = 0;
                    e.next_stage = true;
                    return;
                }
                w.energy.spent = w.energy.entry_spent = std::min(energy.spent, w.energy.limit);
                w.used = w.entry_turbo = turbo;
                w.flow = phase::retry_open;
                w.blend -= .025f;
                e.next_stage = true;
            }
            return;
        }
        // OyControls consumes the dismissing edge before enabling normal controls. A held turbo
        // button stays latched, so dismissing with it never boosts.
        case phase::playing or phase::advance or phase::quit or phase::retry_open or phase::opening or
             phase::world_in or phase::world_hold or phase::world_out or phase::world_skip or phase::stage_in or
             phase::stage_hold or phase::approach or phase::help or phase::golf_setup or phase::golf_card or
             phase::golf_finish => {}
    }
    if (w.flow == phase::help && ((pad.pressed & cross) || (pad.released & menu))) {
        w.flow = phase::playing;
        unsigned held = (pad.held | pad.pressed) & cross;
        if (held)
            w.boosted = 1;
        pad = {};
        pad.held = std::uint16_t(held);
    }
    bool entering = flyby(w.flow) || w.flow == phase::help;
    if (w.flow != phase::playing && !entering)
        return;
    if (!entering && pad.released == triangle) {
        w.flow = phase::ball_select;
        w.selection = next_ball(w.selected,w.mods.bonus,1);
        return;
    }
    if (!entering && pad.released == menu) {
        w.flow = phase::paused;
        w.selection = 0;
        return;
    }
    if (!entering && (pad.pressed & select_btn) && !w.goal.is_bonus && !w.energy.shattered) {
        w.flow = phase::infuser_select;
        w.goal.bonus_cursor = available_infusers(w.result.bonus).empty() ? 4 : 0;
        return;
    }
    advance_party<1>(w,b,std::span<marble_state,1>(static_cast<marble_state *>(&w),1),std::span<camera_state,1>(static_cast<camera_state *>(&w),1),
                     std::span<TickEvents,1>(&e,1),{&pad,1},entering,nullptr,{},nullptr);
}

// Only the padding-free World crosses the snapshot boundary. The immutable board
// outlives the offline session and event delivery stays local to the authority.
template<> struct party<1> {
    [[=sunna::replicated, =sunna::verbatim{}]] World world{};
    const board *level{};
    TickEvents events{};
    void advance(std::span<const input_packet> pads) noexcept { sim::step(world,*level,pads[0],events); }
};
struct solo : input_policy {
    using image = std::array<std::byte, sizeof(World)>;
    using state=party<1>;
    static constexpr auto disclosure = sunna::input_disclosure::shared;
    static state initial(const board &b) noexcept { return {start(b), &b}; }
    [[=hoshino::pure]] static void step(state &s, std::span<const input_packet> inputs, sunna::tick) noexcept {
        s.advance(inputs);
    }
};
using offline_host = sunna::host<sunna::null_endpoint>;
using offline_session = sunna::server_session<solo, offline_host>;
// Dispatch one tick per call so a catch-up burst never hides an intermediate cue.
inline constexpr sunna::session_config cadence{
    .max_players = 1, .max_catch_up = 1, .cadence = {tick_rate, 1}, .retain_debt = true};
inline constexpr auto settings = sunna::offline_host_config<solo>(cadence);
static_assert(settings.has_value());
inline auto open_host() { return offline_host::open(sunna::null_endpoint{}, *settings); }
inline sunna::result<offline_session> bind_stage(offline_host &host, const board &b) {
    auto session = offline_session::open(host, cadence, solo::initial(b))??;
    session.attach_local_player()??;
    return session;
}
}
