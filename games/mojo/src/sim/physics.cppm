export module mojo.step:physics;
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

export namespace mojo::sim {
// AddBallActor initializes +0x79c then +0x7a0. CalculateUpdateRate fixes both clocks.
inline constexpr float radius = std::bit_cast<float>(0x41499999u) + 6.5999994f;
inline constexpr float ratio = .5f;
inline constexpr unsigned increment = 17;
struct contact {
    point offset{}, normal{};
    float distance = radius;
    unsigned actor{};
    float center_z{};
    // The block record's cue and slot. HandleBallCollisionResponse plays the cue above speed 5.
    unsigned cue = mojo::cue::bump, block{};
};
// InsidePolygon (0x26f3d0) uses an angle sum. The precomputed edge
// half-spaces belong to the separate InsidePolygon2 branch.
inline float angle_between(float cosine) noexcept {
    return std::acos(std::clamp(cosine, -1.f, 1.f));
}
inline bool inside_triangle(const stage::face &f, point q) noexcept {
    float sum = 0;
    for (unsigned i = 0; i < 3; ++i) {
        auto a = f.corners[i] - q, b = f.corners[(i + 1) % 3] - q;
        float len = std::sqrt(squared(a) * squared(b));
        if (!len)
            return false;
        sum += angle_between(dot(a, b) / len);
    }
    return double(sum) >= std::bit_cast<double>(0x4018e1a46199999aull);
}
[[=hoshino::pure]] inline bool query(point p, const CollisionGeometry &mesh, unsigned actor, contact &best, float pad, float radius = sim::radius) noexcept {
    float r2 = radius * radius;
    if (squared(p - mesh.center) > mesh.radius_squared + r2 + pad)
        return false;
    bool hit = false;
    for (auto &f : mesh.faces) {
        if (squared(p - f.center) > f.radius_squared + r2)
            continue;
        float d = dot(p, f.normal) + f.distance;
        if (std::abs(d) >= radius)
            continue;
        point q = p - f.normal * d;
        if (std::abs(d) < best.distance && inside_triangle(f, q)) {
            point n = d > 0 ? f.normal : f.normal * (-1.f);
            best = {n * (radius - std::abs(d)), ibuki::normalized(p - q), std::abs(d), actor};
            hit = true;
        } else {
            for (unsigned i = 0; i < 3; ++i) {
                auto a = f.corners[i], edge = f.corners[(i + 1) % 3] - a;
                float length = squared(edge);
                if (length == 0)
                    continue;
                // ClosestPointOnLine 26f070 projects onto the unit edge.
                auto axis = edge * (1.f / std::sqrt(length));
                float along = dot(p - a, axis);
                auto closest = along <= 0                ? a
                               : along * along >= length ? f.corners[(i + 1) % 3]
                                                         : a + axis * along;
                auto delta = p - closest;
                float ds = squared(delta);
                if (ds >= r2)
                    continue;
                if (ds > 0 && ds < best.distance * best.distance) {
                    auto n = ibuki::normalized(delta);
                    best = {n * (radius - std::sqrt(ds)), n, std::sqrt(ds), actor};
                    hit = true;
                }
                // EdgeSphereCollision 26ef60 returns at the first edge inside the radius, even
                // when a later edge of the triangle is closer. Keep it for replay parity.
                break;
            }
        }
        if (hit && actor == 2)
            return true;
    }
    return hit;
}
[[=hoshino::pure]] inline bool query(point p, const CollisionGeometry &mesh, unsigned actor, contact &best) noexcept {
    return query(p, mesh, actor, best, actor == 2 || actor == 4 || actor == 5 ? 1000.f : 0.f);
}
using stage::wrap;
// The UCRT functions are opaque to effect analysis. Inputs are finite and
// callers exclude the zero vector from atan2.
inline float degrees(float y, float x) noexcept {
    return std::atan2(y, x) * std::bit_cast<float>(0x42652ee1u);
}
inline point direction(float angle) noexcept {
    float radians = angle * std::bit_cast<float>(0x3c8efa35u);
    return {std::cos(radians), std::sin(radians), 0};
}
// HandleBallCollisionResponse 250560. The floor latch survives a nearer block
// replacing the winning contact. Block support has a separate one-tick history.
[[=hoshino::pure]] inline void respond(board_state &w, marble_state &m, contact c, TickEvents &e, bool floor_hit = false) noexcept {
    bool grounded = m.grounded, supported = m.block_top;
    m.grounded = floor_hit || c.actor == 27;
    m.block_top = 0;
    if (!c.actor)
        return;
    e.contact = c.actor;
    m.position = m.position + c.offset;
    m.block_top = (c.actor == 2 || c.actor == 3 || c.actor == 4 || c.actor == 5 ||
                   (c.actor >= 33 && c.actor <= 37) || (c.actor >= 44 && c.actor <= 46)) &&
                  m.position.z - c.center_z > radius;
    auto &v = m.velocity;
    float speed = std::sqrt(squared(v));
    point in = speed > 0 ? v * (1.f / speed) : point{};
    v = (in + (c.normal * 2.f) * dot(in * -1.f, c.normal)) * speed;
    auto angle = [&] {
        float len = std::sqrt(squared(in) * squared(v));
        return len > 0 ? angle_between(dot(in, v) / len) : 0.f;
    };
    if (c.actor == 26) {
        float turn = angle();
        float scale = turn < .1f ? .9f : turn > 3.1415f ? .5f : .9f + (turn - .1f) * (.5f - .9f) / 3.0415001f;
        v.x *= scale;
        v.y *= scale;
        if (turn > 1.f && squared(v) > 15.f) {
            e.impact_sound = cue::bump;
            e.impact = true;
        }
    } else if (c.actor == 27 || supported) {
        bool landing = c.actor == 27 && !grounded && v.z * .6f > 8.f && angle() > 1.f;
        float h = std::sqrt(v.x * v.x + v.y * v.y);
        float remaining = h - .04f * ratio;
        m.speed = remaining < .001f ? 0.f : remaining;
        float scale = h > 0 ? m.speed / h : 0.f;
        v.x *= scale;
        v.y *= scale;
        v.z *= (c.actor == 27 ? grounded : supported) ? .85f : .6f;
        if (landing) {
            e.impact_sound = cue::bump;
            e.impact = true;
        }
    } else {
        v = v * .6f;
        if (speed > 5.f) {
            e.impact_sound = c.cue;
            // A colored block or locked/wrong-color container restarts its pulse from the current scale.
            if (c.actor == 2 || c.actor == 5)
                w.pulse.state[c.block] = 3;
        }
    }
    // Block contacts (and supported block tops) fall through to the general case of
    // HandleBallCollisionResponse, which caches the outgoing horizontal speed at +0x44.
    if (c.actor != 26 && c.actor != 27)
        m.speed = std::sqrt(v.x * v.x + v.y * v.y);
}
inline constexpr float dead = std::bit_cast<float>(0x3eaaa64cu);
// Stick filtering at 0x2266a0 precedes radial acceleration in OyControls.
inline float axis(unsigned char v) noexcept {
    float a = (int(v) - 128) / 128.f;
    return std::abs(a) < dead ? 0.f : a;
}
// ReadControls 22698c maps the filtered left stick to menu buttons. Keep
// these edges separate so a partial stick never forces full digital acceleration.
inline unsigned navigation(input_packet pad) noexcept {
    auto x = axis(pad.axes[0]), y = axis(pad.axes[1]);
    return (x < 0 ? 128u : x > 0 ? 32u : 0u) | (y < 0 ? 16u : y > 0 ? 64u : 0u);
}
// PC deviation: wheel units are 1/120 notch. Only clamp in the direction
// of travel so a distant entry camera stays there until zoomed in.
inline void mouse_camera(camera_state &view,input_packet p) noexcept {
    if(p.look_x) {
        // The camera depth basis is (sin yaw sin pitch, cos yaw sin pitch,
        // cos pitch). Positive yaw turns right and decreasing pitch looks up.
        view.yaw=std::fmod(view.yaw+p.look_x*.01f,360.f);
        if(view.yaw<0) view.yaw+=360;
    }
    if(p.look_y) view.pitch=std::clamp(view.pitch+p.look_y*.01f,112.f,178.f);
    if(p.wheel>0 && view.zoom>700) view.zoom=std::max(700.f,view.zoom-p.wheel*.5f);
    if(p.wheel<0 && view.zoom<1200) view.zoom=std::min(1200.f,view.zoom-p.wheel*.5f);
}
inline void camera(camera_state &view, input_packet pad,float ticks=1) noexcept {
    mouse_camera(view,pad);
    if ((pad.held & pad::l1) && view.zoom > 700)
        view.zoom -= 30 * ratio*ticks;
    if ((pad.held & pad::r1) && view.zoom < 1200)
        view.zoom += 30 * ratio*ticks;
    auto response = [](float a) { return a == 0 ? 0.f : a > 0 ? a - dead : a + dead; };
    view.yaw -= response(axis(pad.axes[2])) * (7.5f * ratio)*ticks;
    if (view.yaw < 0)
        view.yaw += 360;
    if (view.yaw >= 360)
        view.yaw -= 360;
    auto delta = response(axis(pad.axes[3])) * (3.f * ratio)*ticks;
    if ((delta < 0 && view.pitch < 178) || (delta > 0 && view.pitch > 112))
        view.pitch = std::clamp(view.pitch - delta, 20.f, 178.f);
}
// OyControls 278d08..278f88. The stored heading runs clockwise from +Y.
inline void steer(point &v,float x,float y,float yaw,float &heading) noexcept {
    float amount = std::min(1.f, std::sqrt(x * x + y * y));
    if (amount > dead) {
        float angle = wrap(degrees(-y, x) - yaw);
        heading = wrap(90.f - angle);
        auto dir = direction(angle);
        float impulse = (amount - dead) * (.7f * ratio);
        v.x += impulse * dir.x;
        v.y += impulse * dir.y;
    }
    float speed = std::sqrt(v.x * v.x + v.y * v.y);
    if (speed > 50.f) {
        auto limited = ibuki::normalized(v) * 50.f;
        v.x = limited.x;
        v.y = limited.y;
    }
    v.z = std::max(v.z, -35.f);
    if (amount <= dead && speed > 1.f)
        heading = wrap(std::bit_cast<float>(0x42b40083u) - degrees(v.y, v.x)); // ComputeHeading 21da60
}
inline point stick(input_packet pad) noexcept {
    // Controller mode bit 2 mirrors digital directions into full-scale axes
    // after byte filtering. Up and left are the last writes for opposing keys.
    float x = pad.held & pad::left ? -1.f : pad.held & pad::right ? 1.f : axis(pad.axes[0]);
    float y = pad.held & pad::up ? -1.f : pad.held & pad::down ? 1.f : axis(pad.axes[1]);
    return {x,y,0};
}
inline void control(point &v, input_packet pad, float yaw, float &heading) noexcept {
    auto axes=stick(pad);
    steer(v,axes.x,axes.y,yaw,heading);
}
// TrackBall 247550. Preserve the previous actor and camera positions in rollback state.
inline void follow(const marble_state &m, camera_state &view) noexcept {
    auto offset = (view.follow - m.position) * ratio;
    auto movement = (view.previous - m.position) * ratio;
    movement.z = -movement.z;
    view.previous = m.position;
    if (std::abs(offset.x) < .01f && std::abs(offset.y) < .01f && std::abs(offset.z) < .01f)
        return;
    auto length = std::sqrt(squared(offset));
    float speed = .3f * (1.2f - length) + .25f * (dot(offset, movement) / length);
    view.follow = view.follow + ibuki::normalized(offset) * (speed * ratio);
}
// ApplyBrake 279cd0, ApplyTurbo 279ff0 and the single-player meter routines 2604d0/260560.
inline void powers(board_state &w, marble_state &m, input_packet pad, TickEvents &e) noexcept {
    auto &v = m.velocity;
    // Keep short PC taps even when both edges fall in one native tick.
    unsigned down = pad.held | pad.pressed;
    if ((down & pad::cross) && !m.boosted && (m.used < 11.f || m.active == effect::turbo || w.has(m,0x20))) {
        m.boosted = 1;
        m.trail = true;
        if (m.active != effect::turbo && !w.has(m,0x20)) m.used += 1;
        // Co-op deviation: turbo follows its owner while the speed pickup sharing 3527 stays put.
        e.play(cue::turbo,true);
        if (m.speed < 30.f) {
            float half = std::sqrt(squared(v)) * .5f;
            if (half > 0)
                v = ibuki::normalized(v) * half;
            v = v + direction(90.f - m.heading) * 10.f;
        }
    }
    // OyControls clears the turbo input latch on release; the trail has its own timer.
    if (!(pad.held & pad::cross)) {
        m.boosted = 0;
    }
    if (down & pad::circle) {
        auto brake = [](float a) {
            if (std::abs(a) <= .01f)
                return a;
            a -= a / 20.f;
            return std::abs(a) < .01f ? 0.f : a;
        };
        // ApplyBrake 279D10 runs twice on first hold. State 2 latches the cue until release.
        // A clear floor latch (+768) skips braking while OyControls still locks steering.
        unsigned repeats = m.grounded ? (m.braking ? 1 : 2) : 0;
        while (repeats--) {
            if (m.speed > .01f) {
                e.brake_center = m.position;
                e.brake_heading = m.heading;
                e.brake_speed = m.speed;
                ++e.brake_sparks;
            }
            v.x = brake(v.x);
            v.y = brake(v.y);
            if (m.braking != 2 && (v.x || v.y)) {
                e.brake_sound = true;
                m.braking = 2;
            }
        }
        if (!m.braking)
            m.braking = 1;
    }
    if (!(pad.held & pad::circle))
        m.braking = 0;
    m.delay += .006f;
    if (m.delay > 2.f) {
        m.used = std::max(0.f, m.used - 1.f);
        m.delay = 0;
    }
}
// UpdateGameLogic 245eb0 advances +0x11300 by 0.5 while +0x760 is set, then
// clears the flag and all five particle records after the 41st qualifying update.
inline void update_turbo_trail(marble_state &m, TickEvents &e) noexcept {
    if (!m.trail)
        return;
    // PC deviation: the PS2's one-frame collision-damage latches have no direct simulation event.
    auto ticks = unsigned(m.trail_ticks) + 1;
    if (ticks > 40) {
        m.trail = 0;
        m.trail_ticks = 0;
        e.turbo_cleared = 1;
    } else
        m.trail_ticks = static_cast<std::uint8_t>(ticks);
}
// MoveBallActor 24f2f4 and createQuaternion 21c460. The cached horizontal
// speed controls angle while the outgoing velocity supplies the axis.
inline void roll(marble_state &m, point v, bool braking) noexcept {
    if (m.speed <= .001f || braking)
        return;
    auto axis = ibuki::normalized({-v.y, v.x, 0});
    if (!axis.x && !axis.y)
        return;
    float angle = (1.8f * m.speed * ratio) * std::bit_cast<float>(0x3c8efa35u) * .5f;
    float sine = std::sin(angle), a = axis.x * sine, b = axis.y * sine, c = std::cos(angle);
    // createQuaternion's own term order for (a, b, 0, c) * roll. ibuki::mul sums the same products
    // in another order, which rounds differently and breaks replay parity: keep this expansion.
    auto [x, y, z, w] = m.roll;
    m.roll = {c * x + a * w + b * z, c * y + b * w - a * z, c * z + a * y - b * x, c * w - a * x - b * y};
}
// DrawBallColorChangeAnimation 253040 and UpdateBallParticles 24c630.
[[=hoshino::hot]] inline void advance_color_fx(
    marble_state &g) noexcept {
    if (!g.color_changing)
        return;
    match (g.color_phase) {
        case 0 => g.color_phase = 1;
        case 1 => {
            if (g.center_alpha > .1f)
                g.center_alpha *= .7f;
            if (g.spark_alpha > .1f)
                g.spark_alpha *= .7f;
            else {
                g.spark_alpha = 128.f;
                g.center_alpha = 11.52f;
                g.orbit_radius = 500.f;
                g.color_phase = 2;
            }
        }
        case 2 => {
            if (g.orbit_radius > 28.49f)
                g.orbit_radius -= 20.f;
            else {
                g.orbit_radius = 28.49f;
                g.color = g.pending_color;
                g.color_changing = false;
                g.color_phase = 0;
            }
        }
        case _ => g.color_changing = false;
    }
}
// MoveHudKeyActorToIcon 25fde0, MoveHudKeyActorToCenter 25ff00 and DrawKey 261d90.
[[=hoshino::hot]] inline void advance_key_hud(
    objectives &g) noexcept {
    if (g.key_hud_mode == 1) {
        g.key_yaw = wrap(g.key_yaw + 14.1f);
        g.key_hud_t += .032f;
        if (g.key_hud_t > 1.f) {
            g.key_hud_t = 0.f;
            g.key_hud_mode = 2;
            g.key_yaw = 0.f;
        }
    } else if (g.key_hud_mode == 3) {
        g.key_yaw = wrap(g.key_yaw - 29.3f);
        g.key_hud_t += .03f;
        if (g.key_hud_t > 1.f) {
            g.key_hud_t = 0.f;
            g.key_hud_mode = 0;
            g.key_yaw = 0.f;
        }
    }
    if (g.key_pulse_rate != 0.f) {
        g.key_scale += g.key_pulse_rate * ratio;
        if (g.key_scale > 3.f) {
            g.key_scale = 3.f;
            g.key_pulse_rate = -g.key_pulse_rate;
        } else if (g.key_scale < 1.f) {
            g.key_scale = 1.f;
            g.key_pulse_rate = 0.f;
        }
    }
}
// Build available infuser colors in PS2 OyControls order (278b3c): Yellow, Blue, Red, Green.
using bonus_choices = std::inplace_vector<unsigned char, 4>;
inline bonus_choices available_infusers(unsigned bonus_mask) noexcept {
    bonus_choices out;
    for (unsigned c : {3u, 2u, 0u, 1u})
        if (bonus_mask & bonus_bit_for(c))
            out.unchecked_push_back(static_cast<unsigned char>(c));
    return out;
}
inline void reset_world(World &w, const board &b, unsigned stage) noexcept {
    auto next = start(b, stage);
    next.tick = w.tick;
    next.prior = w.prior;
    next.unlocked = w.unlocked;
    next.golf_award = w.golf_award;
    next.skip_help = w.skip_help;
    w = next;
}
// DrawWorldTransition 25e2b0 switches scenes under the closed wipe.
inline void enter(World &w, const board &b, bool loading = false) noexcept {
    auto records = w.result.records;
    auto bonus = w.result.bonus;
    auto old = w.mods;
    auto selected = w.selected;
    reset_world(w, b, w.goal.stage);
    w.mods.bonus = old.bonus;
    w.selected = selected;
    w.mods.world_ms = old.world_ms;
    w.mods.total_ms = old.total_ms;
    w.result.records = records;
    w.result.bonus = bonus;
    w.flow = phase::opening;
    auto &c = level(b, w).layout;
    if (loading) {
        w.entry_pitch = c.pitch;
        w.entry_zoom = c.zoom;
    }
    w.yaw = c.flyby_yaw;
    w.pitch = c.flyby_pitch;
    w.zoom = c.flyby_zoom;
    w.follow = c.flyby;
    w.blend = 1;
}
// Called after actor motion, as in UpdateGameLogic 244f00. World and stage
// overlay updates (27f0a0 and 27f520) run on the fixed clock, independent of presentation.
inline void advance_entry(board_state &w, marble_state &m, camera_state &view, const stage::StageDefinition &stage_data, unsigned keys, TickEvents &e) noexcept {
    auto &c=stage_data.layout;
    auto &t = m.blend;
    if (w.flow == phase::approach) {
        t = std::min(1.f, t + .03f * ratio);
        ++w.entry_ticks;
        auto aim = m.position;
        aim.z += 1.2f;
        view.follow = c.flyby + (aim - c.flyby) * t;
        auto delta = stage::shortest_arc(c.yaw - view.approach_yaw);
        view.yaw = view.approach_yaw + delta * t;
        view.pitch = c.flyby_pitch + (view.entry_pitch - c.flyby_pitch) * t;
        view.zoom = c.flyby_zoom + (view.entry_zoom - c.flyby_zoom) * t;
        if (t == 1) {
            w.flow = w.skip_help || stage_data.help.empty() ? phase::playing : phase::help;
            w.record_page = 0;
            if (w.flow==phase::playing && !w.goal.is_bonus) {
                w.ms += increment;
                if (w.energy.drain(increment))
                    w.flow = phase::game_over;
            }
            view.yaw = c.yaw;
            view.pitch = view.entry_pitch;
            view.zoom = view.entry_zoom;
            w.entry_ticks = 0;
            t = 0;
            view.approach_yaw = 0;
        }
        return;
    }
    view.yaw += .5f;
    if (view.yaw >= 360)
        view.yaw -= 360;
    constexpr unsigned accept = pad::cross | pad::start;
    match (w.flow) {
    case phase::retry_open => {
        // DrawOyOverlays 244250 starts only the stage card after DrawTransition.
        t -= .025f;
        if (t < 0) {
            t = 0;
            w.flow = phase::stage_in;
        }
    }
    case phase::opening => {
        t -= .025f;
        if (t < 0) {
            t = 0;
            w.flow = phase::world_in;
        }
    }
    case phase::world_in => {
        t = std::min(1.f, t + .025f);
        if (t == 1)
            w.flow = phase::world_hold;
    }
    case phase::world_hold => {
        if (keys & accept)
            w.flow = phase::world_skip;
        else if (++w.entry_ticks >= 102)
            w.flow = phase::world_out;
    }
    case phase::world_out or phase::world_skip => {
        t -= .025f;
        if (w.flow == phase::world_skip)
            t -= .05f;
        if (t <= 0) {
            t = 0;
            w.entry_ticks = 0;
            w.flow = phase::stage_in;
        }
    }
    case phase::stage_in => {
        ++w.entry_ticks;
        t = std::min(1.f, t + .045f);
        if (t == 1)
            w.flow = phase::stage_hold;
    }
    case phase::stage_hold => {
        // DrawUpper increments by .003 per overlay update. Each half takes 167 draws.
        if (++w.entry_ticks == 167) {
            w.entry_ticks = 0;
            w.record_page ^= 1;
        }
        if (keys & (accept | pad::triangle)) {
            w.flow = phase::approach;
            view.approach_yaw = view.yaw;
            t = 0;
            w.entry_ticks = 0;
            e.sound = cue::confirm;
        }
    }
    case phase::playing or phase::paused or phase::confirm or phase::complete or phase::advance or
         phase::quit or phase::title or phase::quitting or phase::closing or phase::retry_close or
         phase::approach or phase::help or phase::game_over or phase::infuser_select or phase::ball_select or
         phase::world_complete or phase::game_complete or phase::golf_setup or phase::golf_card or phase::golf_finish => {}
    }
}
inline void finish(World &w, TickEvents &e, unsigned target = 10000,
                   std::array<unsigned char, 4> award_order = {0, 2, 3, 1}) noexcept {
    auto &r = w.result;
    if (r.step == result_step::finished) {
        r.step = result_step::wipe;
        w.blend = 0;
    }
    if (r.step == result_step::wipe) {
        w.blend += .025f;
        if (w.blend > 1)
            w.flow = phase::advance;
        return;
    }
    ++r.age;
    w.yaw = wrap(w.yaw + 2);
    if (r.age <= 20) {
        r.beam = std::min(1.f, r.beam + .05f);
        return;
    }
    r.beam = std::max(0.f, r.beam - .01f);
    match (r.step) {
    case result_step::transport => {
        // lightTransportRingZ increments by four until it exceeds 100.
        if (r.age <= 45 && r.scale > .1f) {
            w.position.z += 5.5f;
            r.scale *= .97f;
        } else
            r.scale = 0;
        if (r.age == 47)
            r.step = result_step::arrival;
    }
    case result_step::arrival => {
        r.stage_speed = std::min(15.f, r.stage_speed + 1);
        r.complete_speed = std::min(15.f, r.complete_speed + 1);
        r.stage_x -= int(r.stage_speed);
        r.complete_x += int(r.complete_speed);
        if (r.stage_x < 264) {
            r.stage_x = 264;
            r.stage_speed *= -.6f;
        }
        if (r.complete_x > 224) {
            r.complete_x = 224;
            r.complete_speed *= -.6f;
        }
        if (r.stage_x == 264 && r.complete_x == 224) {
            e.sound = r.settle(w.ms, target, award_order, w.goal.is_bonus, w.goal.bonus_cleared);
            e.ranked = !w.goal.is_bonus && r.rank < 3;
        }
    }
    case result_step::reward => {
        r.stage_y = -100;
        r.complete_y = 800;
        if (++r.delay > 300) {
            r.delay = 0;
            r.step = result_step::departure;
        }
    }
    case result_step::departure => {
        r.stage_speed = std::min(15.f, r.stage_speed + 1);
        r.stage_y -= int(r.stage_speed);
        r.complete_y += int(r.stage_speed);
        if (r.stage_y <= 0 && r.complete_y >= 640) {
            r.step = result_step::times;
            r.delay = 1;
        }
    }
    case result_step::times => {
        r.flash = (r.flash + 1) % 20;
        if (++r.delay > 200)
            r.step = result_step::finished;
    }
    case result_step::finished or result_step::wipe => {}
    }
}
// CheckTransporterCollision 270280 and UpdateTransporterParticles 26fec0.
inline bool transport_step(marble_state &m, camera_state &view, const stage::StageLayout &layout, TickEvents &e) noexcept {
    using enum World::transit;
    if (layout.portals.size() != 2)
        return false;
    auto center = [&](unsigned i) { return layout.elements[layout.portals[i]].center; };
    // UpdateTransporterParticles uses actor +360 for both idle angle
    // and burst size. Each end resumes its own idle cycle at 1.
    for (unsigned i=0;i<2;++i) {
        if (m.traveling() && i==m.endpoint) continue;
        auto &angle = m.portal_phase[i];
        angle += .25132743f * ratio;
        if (angle > 2 * std::numbers::pi_v<float>)
            angle -= 2 * std::numbers::pi_v<float>;
    }
    if (m.travel == departing) {
        auto before = m.portal_phase[m.endpoint];
        m.portal_phase[m.endpoint] += .8f * ratio;
        e.portal_burst = before <= 9.5f && m.portal_phase[m.endpoint] > 9.5f;
        if (m.portal_phase[m.endpoint] > 19.5f) {
            m.portal_phase[m.endpoint] = 1;
            m.endpoint ^= 1;
            m.travel = arriving;
            m.portal_phase[m.endpoint] = 20.f;
            m.position = center(m.endpoint);
            view.follow = view.previous = m.position;
            e.relocated = true;
        }
        return true;
    }
    if (m.travel == arriving) {
        m.portal_phase[m.endpoint] -= .75f * ratio;
        if (m.portal_phase[m.endpoint] < 1.f) {
            m.portal_phase[m.endpoint] = 1.f;
            m.travel = wait_exit;
        }
        return true;
    }
    for (unsigned i = 0; i < 2; ++i)
        if (squared(m.position - center(i)) < 625.f) {
            if (m.travel == wait_exit)
                return false;
            m.velocity = {};
            m.speed = 0;
            m.travel = departing;
            m.endpoint = i;
            e.sound = cue::portal;
            // Co-op deviation: separate a remote portal from the same menu cue.
            e.portal_sound=true;
            return true;
        }
    m.travel = ready;
    return false;
}
// AwardBonusBall 24e420. The three world families each unlock a model then two upgrades.
constexpr unsigned ball_flag(unsigned model) noexcept { return model ? 16u << (3*(model-1)) : 0; }
inline unsigned award_ball(World &w) noexcept {
    if ((w.result.bonus & 15)!=15)
        return 0;
    unsigned family = (campaign::world(w.goal.stage)-1)%3;
    unsigned bit = ball_flag(family+1);
    constexpr unsigned cues[]{cue::ball_one,cue::ball_two,cue::ball_three};
    for (unsigned i=0;i<3;++i,bit<<=1)
        if (!(w.mods.bonus & bit)) {
            w.mods.bonus |= bit;
            w.mods.award = bit;
            return i ? cue::upgrade : cues[family];
        }
    return 0;
}
inline unsigned char next_ball(unsigned cursor,unsigned unlocked,int direction) noexcept {
    do cursor=(cursor+4+direction)%4;
    while(cursor && !(unlocked&ball_flag(cursor)));
    return static_cast<unsigned char>(cursor);
}

// Co-op deviation: private menus share solo navigation but submit the choice
// to the authority. A canceled or unchanged infuser never consumes a charge.
struct selector_result {
    unsigned sound{};
    unsigned char cursor{};
    bool closed{};
    std::optional<unsigned char> choice{};
};
inline selector_result select_item(const World &w, input_packet p) noexcept {
    selector_result r{};
    if(w.flow==phase::ball_select) {
        r.cursor=w.selection;
        if(p.pressed&pad::horizontal) {
            r.cursor=next_ball(r.cursor,w.mods.bonus,p.pressed&pad::right?1:-1);
            r.sound=cue::move;
        }
        if(p.released&pad::cross) {r.choice=r.cursor;r.sound=cue::equip;}
        r.closed=p.released&(pad::cross|pad::triangle|pad::circle);
        if(r.closed) r.cursor=0;
        return r;
    }
    auto avail=available_infusers(w.result.bonus);
    r.cursor=w.goal.bonus_cursor;
    // Address the color, since a teammate can consume an earlier row.
    if(p.direct) {
        unsigned i=0;
        while(i<avail.size() && avail[i]+9!=p.direct) ++i;
        if(i==avail.size()) return r;
        if(r.cursor!=i) r.sound=cue::move;
        r.cursor=i;
    }
    if(!avail.empty() && r.cursor>=avail.size()) r.cursor=avail.size()-1;
    if(!avail.empty() && (p.pressed&pad::up) && r.cursor) {
        --r.cursor;r.sound=cue::move;
    } else if((p.pressed&pad::down) && r.cursor+1u<avail.size()) {
        ++r.cursor;r.sound=cue::move;
    } else if((p.pressed&pad::cross) && !avail.empty()) {
        auto color=avail[r.cursor];
        if(w.effective_color()!=color) r.choice=color;
        r.closed=true;
    } else if(p.pressed&(pad::select|pad::start|pad::circle|pad::triangle)) {
        r.closed=true;r.sound=cue::confirm;
    }
    return r;
}
// MovePlatformActor uses squared distance to ease both ends of each segment.
inline void advance_platform(platform_motion &p, const stage::platform_path &path) noexcept {
    unsigned next = (p.node+1) % path.count;
    auto speed = path.rate;
    for (auto i : {p.node,next}) {
        auto d = squared(p.position-path.nodes[i]), r = path.range[i]*path.range[i];
        if (r > 0 && d <= r)
            speed *= path.slow[i]+(path.cruise[i]-path.slow[i])*(d/r);
    }
    p.fraction = std::clamp(p.fraction+speed*ratio,0.f,1.f);
    auto from = path.nodes[p.node];
    auto position = from+(path.nodes[next]-from)*p.fraction;
    p.delta = position-p.position;
    p.position = position;
    if (p.fraction == 1) {
        p.fraction = 0;
        p.node = next;
    }
}
inline void field(board_state &w, marble_state &m, point center, float force) noexcept {
    auto d = m.position-center;
    d.z = 0;
    float r2 = squared(d);
    if (r2 >= 250000.f || !r2 || m.active == effect::demagnetize || w.has(m,0x100))
        return;
    if (m.active == effect::magnet)
        force *= 2.5f;
    m.velocity = m.velocity + ibuki::normalized(d)*(ratio*(force/std::max(r2,2500.f)));
}
inline void shatter(board_state &w, marble_state &m, const stage::StageLayout &l, TickEvents &e) noexcept {
    if (m.respawn)
        return;
    e.shatter = true;
    if (e.fell)
        e.sound = cue::fall;
    else
        e.play(cue::shatter);
    m.velocity = {};
    m.active = effect::none;
    m.size = 1;
    // Arrival restores contacts before steering. A shattered marble must
    // not carry the exit's steering lock back to its spawn.
    if (m.travel==World::transit::arriving) {
        m.portal_phase[m.endpoint]=1;
        m.travel=World::transit::ready;
    }
    // The shatter-to-respawn interval still needs a live checkpoint.
    m.respawn = 60;
    if (w.goal.is_bonus) {
        w.flow = phase::complete;
        m.origin_z = m.position.z;
        e.cleared = true;
    } else if (w.energy.drain(l.death_cost*1000)) {
        w.energy.shattered = 1;
        w.flow = phase::game_over;
    }
}
inline void remove(board_state &w, unsigned i, TickEvents &e, unsigned sound) noexcept {
    w.broken.set(i);
    e.destroyed.set(i);
    e.play(sound);
}
// UpdateGameLogic walks the actor list in creation order. MoveBallActor
// resolves contacts first, then the patrols and guards each advance once.
inline void advance_enemy(board_state &w, const stage::StageLayout &l, unsigned slot,
                          std::span<const marble_state> balls, unsigned active) noexcept pre(balls.size()<=32) {
    auto &element = l.elements[slot];
    auto &enemy = w.enemies[element.enemy_index];
    ++enemy.age;
    auto before = enemy.position;
    if (element.kind == 36) {
        auto target = element.center;
        // MoveSmartEnemyActor 271228 measures XY from the fixed spawn.
        // Co-op deviation: consider only active partners, in slot order.
        float range=l.guard_range*l.guard_range;
        bool chasing=false;
        for (unsigned i=0;i<balls.size();++i) {
            auto &ball=balls[i];
            // +508 excludes shatter and diode modes. A transporter changes
            // the ball's update flag (+6), while its own actor holds the mode.
            if (!(active & (1u<<i)) || ball.respawn || ball.diode_phase) continue;
            auto delta=ball.position-element.center;
            float d=delta.x*delta.x+delta.y*delta.y;
            if (d>=range) continue;
            range=d;
            target=ball.position+ball.velocity;
            chasing=true;
        }
        if (chasing) enemy.returning=10;
        else if (enemy.returning) {
            --enemy.returning;
            return;
        }
        auto d = target-before;
        enemy.velocity = ibuki::normalized(d)*(l.guard_speed*std::min(1.f,.01f*std::sqrt(squared(d))));
        enemy.velocity.z = 0;
    }
    enemy.position = before+enemy.velocity*ratio;
    if (element.kind != 36) {
        for (unsigned i=0;i<l.elements.size();++i) {
            auto &wall = l.elements[i];
            // MoveEnemyActor tests flag 2. AddStarActor has a marble
            // contact mesh but never sets the patrol obstruction flag.
            if (w.broken.test(i) || is_infuser_kind(wall.kind) || !stage::traits_of(wall.kind_enum()).collision_rsid)
                continue;
            auto p = before-wall.center, q = enemy.position-wall.center;
            if (std::abs(q.y)<=45 && ((p.x < -45 && q.x >= -45) || (p.x > 45 && q.x <= 45)))
                enemy.velocity.x = -enemy.velocity.x;
            if (std::abs(q.x)<=45 && ((p.y < -45 && q.y >= -45) || (p.y > 45 && q.y <= 45)))
                enemy.velocity.y = -enemy.velocity.y;
        }
    }
    marble_state rotation{};
    rotation.speed = std::sqrt(squared(enemy.velocity));
    rotation.roll = enemy.roll;
    roll(rotation,enemy.velocity,false);
    enemy.roll = rotation.roll;
}
inline void advance_enemy(World &w, const stage::StageLayout &l, unsigned slot) noexcept {
    advance_enemy(w,l,slot,{static_cast<const marble_state *>(&w),1},1);
}
inline void enemy_contact(board_state &w, marble_state &m, const stage::StageLayout &l, unsigned slot, TickEvents &e) noexcept {
    auto separation = m.position-w.enemies[l.elements[slot].enemy_index].position;
    if (separation.x*separation.x + separation.y*separation.y < 2500 &&
        std::abs(separation.z) < 50.f + radius*(m.active == effect::shrink ? .6f : 1.f) && !m.respawn) {
        if (m.active == effect::killer || w.has(m,0x1000)) {
            remove(w,slot,e,cue::shatter);
            m.active = effect::none;
        } else
            shatter(w,m,l,e);
    }
}
inline void pickup(board_state &w, marble_state &m, const stage::StageLayout &l, unsigned slot, TickEvents &e) noexcept {
    auto kind = l.elements[slot].kind;
    auto &active = m.active;
    auto spec = stage::traits_of(kind);
    if (!spec.hazard) {
        active = spec.power;
        remove(w,slot,e,spec.cue);
    } else if (kind==unsigned(stage::element_kind::hazard)) {
        if (active!=effect::killer && !w.has(m,0x1000)) {
            shatter(w,m,l,e);
            return;
        }
        if (active==effect::killer) active=effect::none;
        remove(w,slot,e,cue::shatter);
    } else if (active==effect::shield || w.has(m,0x800) || (spec.power==effect::magnet && w.has(m,0x100))) {
        // BreakBlockActor preserves the pickup with a permanent shield on
        // Slow, Drain, Reverse and Magnet. Wobble and Shrink always clear it.
        bool preserve = w.has(m,0x800) && (spec.power==effect::slow || spec.power==effect::drain ||
                                         spec.power==effect::reverse || spec.power==effect::magnet);
        if (!preserve) active=effect::none;
        remove(w,slot,e,cue::shield_block);
    } else {
        if (kind == unsigned(stage::element_kind::random_hazard)) {
            m.sequence = 1664525u*m.sequence+1013904223u;
            spec = stage::traits_of(unsigned(stage::element_kind::slow_hazard) + (m.sequence>>16)%6);
        }
        active = spec.power == effect::reverse && active == effect::reverse ? effect::none : spec.power;
        remove(w,slot,e,spec.cue);
    }
    // UpdateGameLogic decrements adversityDurations only in multiplayer.
}
// HandleBallCollisionResponse 250b58 / 250f60 subtracts actor yaw. The mesh's half turn points north out of the entry face.
inline point entry_normal(const stage::element &cell) noexcept
    pre((cell.kind >= 42 && cell.kind <= 45) || (cell.kind >= 31 && cell.kind <= 34)) {
    constexpr point axes[]{{0,1,0},{1,0,0},{0,-1,0},{-1,0,0}};
    if (cell.kind >= 42) return cell.global(axes[cell.kind-42]);
    return cell.global(axes[cell.kind-31]) * -1.f;
}
inline bool open_side(const stage::element &cell, point normal) noexcept {
    if (cell.kind == 35) return normal.z > .98480775f;
    normal.z = 0;
    return dot(ibuki::normalized(normal),entry_normal(cell)) > .98480775f;
}
constexpr unsigned golf_balls(unsigned tier) noexcept {
    return tier==3 ? 0x1ff0u : tier==2 ? 0xdb0u : 0;
}
constexpr unsigned golf_tier(unsigned strokes) noexcept {
    return strokes<30 ? 3 : strokes<40 ? 2 : 0;
}
constexpr unsigned golf_award_tier(const golf_round &g,unsigned player) noexcept {
    if(player>=g.players || player>=g.scores.front().size()) return 0;
    for(auto &hole:g.scores) if(!hole[player]) return 0;
    return golf_tier(g.total(player));
}
}
