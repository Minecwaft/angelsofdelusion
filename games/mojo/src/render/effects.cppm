export module mojo.effects;
import norma;
import hoshino;
import std;
import ibuki;
import mojo.stage;

export namespace mojo::effects {
using stage::point;

// TextOutputDraw 2813a0 uses a 96 x 96 matrix of pair advances.
// Only the last character contributes its own width.
struct font_metrics {
    struct glyph {
        unsigned short x;
        unsigned char y, w;
    };
    std::array<glyph, 96> letters{};
    std::array<unsigned char, 96 * 96> travel{};
    bool load(std::span<const std::byte> data, unsigned height) noexcept {
        if (data.size() != 16 + sizeof(letters) + sizeof(travel) || hoshino::load_le<unsigned short>(data, 0) != 96 ||
            hoshino::load_le<unsigned short>(data, 2) != height || hoshino::load_le<unsigned short>(data, 4) != 3)
            return false;
        std::memcpy(letters.data(), data.data() + 16, sizeof(letters));
        std::memcpy(travel.data(), data.data() + 16 + sizeof(letters), sizeof(travel));
        return true;
    }
    static constexpr unsigned index(char ch) noexcept {
        unsigned c = static_cast<unsigned char>(ch);
        return (c >= 32 && c <= 127 ? c : '?') - 32;
    }
    unsigned advance(char a, char b) const noexcept { return travel[96 * index(a) + index(b)]; }
    void layout(std::string_view line, float x, float scale, auto emit) const noexcept {
        unsigned previous = letters.size();
        for (char ch : line) {
            auto idx = index(ch);
            if (previous < letters.size())
                x += float(travel[letters.size() * previous + idx]) * scale;
            previous = idx;
            if (idx) emit(x, letters[idx]);
        }
    }
    unsigned width(std::string_view line) const noexcept {
        if (line.empty())
            return 0;
        unsigned total = letters[index(line.back())].w;
        for (std::size_t i = 1; i < line.size(); ++i)
            total += advance(line[i - 1], line[i]);
        return total;
    }
};

// ComposeCameraXform 24a780. Camera rotations are Z, Y, X in that order.
// The original viewport is 640 by 448 before display aspect correction.
struct view_basis {
    point right, down, depth;
    static constexpr float horizontal = 1.5f, vertical = 2.8f;
    static view_basis from(float yaw, float roll, float pitch) noexcept {
        constexpr float rad = std::numbers::pi_v<float> / 180.f;
        const auto b = ibuki::basis3::from_zyx(yaw * rad, roll * rad, pitch * rad);
        return {b.right, b.down, b.depth};
    }
    point project(point p, point eye, float zoom) const noexcept {
        auto dot = [&](point v) { return v.x * (p.x - eye.x) + v.y * (p.y - eye.y) + v.z * (p.z - eye.z); };
        return {horizontal * dot(right), vertical * dot(down), dot(depth) + zoom};
    }
};
struct [[=hoshino::packed{120, 4}]] scene_parameters {
    stage::lighting lights;
    view_basis camera;
};
static_assert(sizeof(scene_parameters) == 120);
using rotation = ibuki::quat;
// Angles in degrees through the original's single-precision degree-to-radian constant.
inline rotation axis_angle(point axis, float angle) noexcept {
    return ibuki::axis_angle(axis, angle * std::bit_cast<float>(0x3c8efa35u));
}
inline rotation mul_quat(rotation a, rotation b) noexcept { return ibuki::mul(a, b); }
// DrawOyViewport 2444a0 and MoveMoonRockActor 248b30 use fixed axes. Accumulate angles to avoid quaternion drift.
struct environment {
    double backdrop{}, belt{}, belt_light{}, stars{}, rocks{};
    point rate{};

    void tick(point increments, bool menu, bool reset_rocks) noexcept {

        rate = increments;
        backdrop = std::fmod(backdrop + rate.x, 360.);
        if (reset_rocks)
            rocks = 0;
        if (!menu) {
            belt_light = std::fmod(belt_light + rate.y, 360.);
            belt = std::fmod(belt + rate.y * .5, 720.);
            stars = std::fmod(stars + rate.z, 360.);
            // The actor starts at identity on the first environment draw.
            if (!reset_rocks)
                rocks = std::fmod(rocks + .02, 720.);
        }
    }
    rotation background(float alpha) const noexcept {
        return axis_angle({0, 0, 1}, float(backdrop - rate.x * (1 - alpha)));
    }
    rotation asteroids(float alpha) const noexcept {
        return axis_angle({.5f, .1f, .5f}, float(belt - rate.y * .5 * (1 - alpha)));
    }
    rotation starfield(float alpha) const noexcept {
        return axis_angle({0, 0, 1}, float(stars + 2. - rate.z * (1 - alpha)));
    }
    rotation moon_rock(float alpha) const noexcept {
        return axis_angle({1, 1, 1}, float(rocks == 0 ? 0 : rocks - .02 * (1 - alpha)));
    }
};

// SLUS rand 2387d0, RandomNumberFloat 21e090 and RandomNumber 21e100.
// Keep the presentation stream independent of replicated gameplay.
struct random_sequence {
    std::uint64_t state{1};
    constexpr unsigned next() noexcept {
        state = state * 0x5851f42d4c957f2dull + 1;
        return unsigned(state >> 32) & 0x7fffffffu;
    }
    constexpr float between(unsigned low, unsigned high) noexcept {
        float unit = float(next()) * 0x1p-31f;
        return float(low) + float(high - low) * unit;
    }
    // RandomNumber 21e100 truncates toward zero; the bounds may be in either order.
    constexpr int number(int low, int high) noexcept {
        float unit = float(next()) * 0x1p-31f;
        return int(float(low) + float(high - low) * unit);
    }
};

// AddStarSparks 2549d0, MoveStarSpark 24c150. All six sparks advance the
// same radius, but retain independent random orientations and 50-sample trails.
struct star_orbit {
    using fx = stage::marble_effect;
    static constexpr unsigned capacity = 6 * (fx::length + 1) + 1;
    struct spark_path {
        float phase{}, tilt{}, yaw{};
        std::array<point, fx::length + 3> trail{};
    };
    std::array<spark_path, 6> paths{{{.33f,90,0},{.66f,90,0},{.99f,90,0},
                                    {.33f,0,90},{.66f,0,90},{.99f,0,90}}};
    float radius{10}, delta{1}, pulse{}, previous{};
    unsigned samples{};
    // Only the orbit phase uses the EE table. Rotation matrices use fractional angles.
    static point head(float phase, float tilt, float yaw, float distance) noexcept {
        constexpr float rad = std::numbers::pi_v<float> / 180.f;
        auto dir = fx::circle[unsigned(phase) % 360];
        float u = distance * dir.x, v = distance * dir.y;
        float sx = std::sin(tilt * rad), cx = std::cos(tilt * rad), sy = std::sin(yaw * rad);
        return {u * std::cos(yaw * rad), v * cx + u * sy * sx, v * sx - u * sy * cx};
    }
    [[=hoshino::hot]] void tick(random_sequence &random) noexcept {
        auto advance = [](float a) { return a > 360.f ? a - 360.f : a; };
        previous = pulse;
        pulse = advance(pulse + fx::advance);
        for (auto &p : paths) {
            if (radius == 40) delta = -1;
            if (radius == 15) delta = 1;
            radius += delta;
            p.phase = advance(p.phase + 2.25f);
            p.tilt = advance(p.tilt + random.between(0, 5));
            p.yaw = advance(p.yaw + random.between(0, 5));
            auto start = head(p.phase, p.tilt, p.yaw, radius);
            auto &t = p.trail;
            std::move_backward(t.begin(), t.end()-3, t.end());
            for (unsigned j = 0; j < 3; ++j)
                t[j] = ibuki::lerp(start, t[3], float(j)/3);
        }
        samples = std::min(fx::length, samples + 3);
    }
    template<class Emit> void draw(point center, float alpha, Emit emit) const noexcept {
        for (auto &p : paths) {
            auto at = [&](unsigned j) {
                auto q = ibuki::lerp(p.trail[j+3], p.trail[j], alpha);
                return point{center.x+q.x, center.y+q.y, center.z+q.z};
            };
            for (unsigned j=0; j<samples; ++j)
                emit(at(j), 2.f, float(unsigned(128.f - 2.304f*j))/128.f);
            if (samples) emit(at(0),4.f,1.f);
        }
        auto halo = [](float phase) { return 30.f + 5.f * fx::circle[unsigned(phase)%360].x; };
        emit(center,std::lerp(halo(previous),halo(pulse),alpha),1.f);
    }
};

// UpdateExplosionParticleState 24deb0. The original advances in ten-unit
// steps and stores two linearly spaced trail samples per rendered game tick.
struct ember {
    point velocity{};
    unsigned age{}, lifetime{};
    bool active{};
    point origin{};
    float gravity = 800; // record +0x36c: 800 for explosions, 1500 for impact and brake sparks
    // DrawBallActor 252440 uses the same explosion with wider angles
    // and an 800-unit speed ceiling for the shattering marble.
    static ember create(random_sequence &r, bool marble = false, float radius = 0,
                        unsigned duration = 1500) noexcept {
        unsigned limit = marble ? 800 : 500;
        float speed = radius ? r.between(0, 0) : r.between(limit / 2, limit);
        float vertical = radius ? r.between(750, 1500) : r.between(limit / 2, limit);
        auto azimuth = unsigned(r.between(0, 360)) % 360;
        auto elevation = unsigned(r.between(marble ? 0 : 30, marble ? 180 : 150));
        unsigned life = unsigned(float(duration) * (.01f * r.between(80, 100)));
        auto dir = stage::marble_effect::circle[azimuth];
        // The radius form (ice blocks and the transport, f15 = 0 at 246b8c and 2757f0) has no
        // gravity. Block and marble explosions pass 800.
        return {{speed * dir.x, speed * dir.y, vertical * stage::marble_effect::circle[elevation].y},
                0,
                life,
                true,
                {radius * dir.x, radius * dir.y, radius * stage::marble_effect::circle[elevation].x},
                radius ? 0.f : 800.f};
    }
    unsigned length() const noexcept { return std::min(50u, 2 * (age / 10 + 1)); }
    float opacity() const noexcept { return float(lifetime - (age ? age - 10 : 0)) / float(lifetime); }
    point offset(unsigned time) const noexcept {
        float t = .002f * (float(time) * .5f);
        return {t * velocity.x, t * velocity.y, t * velocity.z - .5f * ((gravity * t) * t)};
    }
    point sample(unsigned j) const noexcept {
        if (age <= j * 5)
            return {};
        unsigned t = age - j * 5;
        if (!(j & 1))
            return offset(t);
        return ibuki::lerp(offset(t - 5), offset(t + 5), .5f);
    }
};
static_assert(sizeof(ember) <= 64);

// CreateImpactParticles 24cc70 and CreateBrakeParticles 24d090 share the explosion record.
// Gravity is at +0x36c. The spawn point is the local origin.
struct spark_shape {
    int horizontal, vertical, azimuth_low, azimuth_high, elevation_low, elevation_high, lifetime;
    float gravity;
};
inline ember spark(random_sequence &r, const spark_shape &k) noexcept {
    float h = float(r.number(k.horizontal / 2, k.horizontal));
    float v = float(r.number(k.vertical / 2, k.vertical));
    auto azimuth = unsigned(r.number(k.azimuth_low, k.azimuth_high)) % 360;
    auto elevation = unsigned(r.number(k.elevation_low, k.elevation_high)) % 360;
    auto life = unsigned(int(float(k.lifetime) * (float(r.number(80, 100)) / 100.f)));
    auto dir = stage::marble_effect::circle[azimuth];
    ember e{{h * dir.x, h * dir.y, v * stage::marble_effect::circle[elevation].y}, 0, life, true, {}, k.gravity};
    return e;
}
// One player's impact and brake sparks. MoveBallActor 24f59c/24f6b4 clears all fifteen impact
// records and refills them; ApplyBrake 279e8c takes the first free of 25 brake records.
struct sparks {
    struct slot {
        point center{};
        ember e{};
    };
    std::array<slot, 15> impact{};
    std::array<slot, 25> brake{};
    // UpdateTurboParticles 24d3f0 writes opacity (+0x370) before aging.
    // CreateTurboParticles 24d4a0 inherits the previous occupant's opacity.
    std::array<slot, 5> turbo{};
    std::array<float, 5> turbo_opacity{};
    bool initial_drop{true};
    static int impact_speed(float speed) noexcept {return int(50.f*speed);}
    // Wall or floor impact at the corrected ball center. `speed` is the cached actor speed (+0x44).
    [[=hoshino::hot]] void hit(random_sequence &r, point center, float speed) noexcept {
        int cap = impact_speed(speed);
        for (auto &s : impact)
            s = {center, spark(r, {cap, cap, 0, 360, 0, 180, 200, 1500.f})};
    }
    static std::pair<int, int> rear_angles(float heading) noexcept {
        float back = 90.f - (180.f + heading);
        return {int(stage::wrap(back - 50.f)), int(stage::wrap(back + 50.f))};
    }
    // One ApplyBrake call: behind the heading (+0x64) within 50 degrees, 25 units below center.
    [[=hoshino::hot]] void skid(random_sequence &r, point center, float heading, float speed) noexcept {
        for (auto &s : brake)
            if (!s.e.active) {
                auto [low, high] = rear_angles(heading);
                int cap = int(50.f * speed);
                s = {{center.x, center.y, center.z - 25.f}, spark(r, {cap, cap, low, high, 60, 120, 200, 1500.f})};
                return;
            }
    }
    // UpdateExplosionParticleState 24deb0: ten age units per update, expiring at the lifetime.
    static void advance(slot &s) noexcept {
        if (s.e.active) {
            s.e.age += 10;
            s.e.active = s.e.age < s.e.lifetime;
        }
    }
    // DrawImpactParticles advances after drawing; UpdateBrakeParticles runs in UpdateGameLogic
    // before the draw, so a new brake spark is first drawn ten units old.
    [[=hoshino::hot]] void tick_impact() noexcept {
        for (auto &s : impact)
            advance(s);
    }
    [[=hoshino::hot]] void tick_brake() noexcept {
        for (auto &s : brake)
            advance(s);
    }
    [[=hoshino::hot]] void tick_turbo() noexcept {
        for (unsigned i = 0; i < turbo.size(); ++i)
            if (turbo[i].e.active) {
                auto &e = turbo[i].e;
                turbo_opacity[i] = float(int(e.lifetime) - int(e.age)) / float(e.lifetime);
                advance(turbo[i]);
            }
    }
    void clear_turbo() noexcept {
        for (auto &s : turbo)
            s = {};
        turbo_opacity.fill(0.f);
    }
    // DrawActorParticles 244bd0: one record per draw behind the heading at five times the
    // cached speed, with no elevation and no gravity.
    [[=hoshino::hot]] void boost(random_sequence &r, point center, float heading, float speed) noexcept {
        for (auto &s : turbo)
            if (!s.e.active) {
                auto [low, high] = rear_angles(heading);
                int cap = int(std::abs(5.f * speed));
                s = {center, spark(r, {cap, cap, low, high, 0, 0, 100, 0.f})};
                return;
            }
    }
    // DrawTurboParticles 24d2b0: the impact trail shape at alpha 128 times the stored opacity.
    template <class Emit> void draw_turbo(float alpha, Emit &&emit) const noexcept {
        for (unsigned i = 0; i < turbo.size(); ++i)
            if (turbo[i].e.active)
                draw(turbo[i], alpha, 128.f * turbo_opacity[i], 2.304f, 5.f, 1.f, turbo[i].e.length(), emit);
    }
    unsigned turbo_size() const noexcept {
        unsigned n = 0;
        for (auto &s : turbo)
            n += s.e.active ? s.e.length() + 1 : 0;
        return n;
    }
    // DrawSpark 24c7f0: fptoui discards negative alpha. A negative size mirrors the same VU1 quad.
    template <class Emit>
    static void draw(const slot &s, float alpha, float a0, float da, float s0, float ds, unsigned length,
                     Emit &&emit) noexcept {
        auto &p = s.e;
        auto at = [&](unsigned j) {
            auto v = ibuki::lerp(p.sample(j + 2), p.sample(j), alpha);
            return point{s.center.x + v.x, s.center.y + v.y, s.center.z + v.z};
        };
        float a = a0, size = s0;
        for (unsigned j = 0; j < length; ++j, a -= da, size -= ds)
            if (a >= 1.f && size != 0)
                emit(at(j), std::abs(size), float(unsigned(a)) / 128.f);
        if (a0 >= 1.f)
            emit(at(0), 4.f, float(unsigned(a0)) / 128.f);
    }
    // DrawImpactParticles 24cb94: alpha 128 * (lifetime - age) / lifetime, size 5 shrinking by 1.
    template <class Emit> void draw_impact(float alpha, Emit &&emit) const noexcept {
        for (auto &s : impact)
            if (s.e.active)
                draw(s, alpha, 128.f * (float(int(s.e.lifetime) - int(s.e.age)) / float(s.e.lifetime)), 2.304f, 5.f,
                     1.f, s.e.length(), emit);
    }
    // DrawBrakeParticles 24cf7c: alpha 160 falling by 1.1, size 10 shrinking by 1. The trail has
    // two samples per completed update.
    template <class Emit> void draw_brake(float alpha, Emit &&emit) const noexcept {
        for (auto &s : brake)
            if (s.e.active)
                draw(s, alpha, 160.f, 1.1f, 10.f, 1.f, std::min(50u, 2 * (s.e.age / 10)), emit);
    }
    unsigned impact_size() const noexcept {
        unsigned n = 0;
        for (auto &s : impact)
            n += s.e.active ? s.e.length() + 1 : 0;
        return n;
    }
    unsigned brake_size() const noexcept {
        unsigned n = 0;
        for (auto &s : brake)
            n += s.e.active ? std::min(50u, 2 * (s.e.age / 10)) + 1 : 0;
        return n;
    }
};
struct burst {
    point center{};
    bool active{};
    bool ring{};
    unsigned ring_slot{}; // Co-op deviation: one departure ring per player.
    // Material 3001 + color. Ice (4) and the stationary transport ring use 3005.
    unsigned char color{};
    unsigned emitted{30};
    std::array<ember, 30> particles{};
    // DrawBlockActorModel 275a20 bursts at 500/500 with gravity 800. DrawIceBlockActorModel
    // 275780 rises at 750-1500 from a 25-unit radius without gravity.
    void start(point pos, random_sequence &r, bool marble, unsigned char tint = 0) noexcept {
        active = true;
        ring = false;
        color = tint;
        emitted = 30;
        center = pos;
        for (auto &p : particles)
            p = tint == 4 ? ember::create(r, false, 25, 1500) : ember::create(r, marble);
    }
};

// CreateParticleExplosion 24dfc0. DrawBlockActorModel 275a20 activates all
// thirty slots immediately. The transport ring releases one more every 30 age units.
struct explosions {
    random_sequence random{};
    std::array<burst, 15> slots{};
    [[=hoshino::hot]] bool spawn(point pos, bool marble = false, unsigned char color = 0) noexcept {
        for (auto &b : slots)
            if (!b.active) {
                b.start(pos, random, marble, color);
                return true;
            }
        return false;
    }
    // DrawStageCompleteAnimation 246c68 / 246f68. The stationary ring
    // uses material 3005. Each ascending burst uses the marble color.
    [[=hoshino::hot]] void transport(point center, float radius, bool ring, unsigned char tint = 0, unsigned duration = 300, unsigned slot=0) noexcept {
        if (ring)
            for (auto &b : slots)
                if (b.active && b.ring && b.ring_slot==slot)
                    return;
        for (auto &b : slots)
            if (!b.active) {
                b.center = center;
                b.active = true;
                b.ring = ring;
                b.ring_slot=slot;
                b.color = ring ? 4 : tint;
                b.emitted = ring ? 1 : 30;
                for (unsigned i = 0; i < 30; ++i) {
                    auto &p = b.particles[i];
                    p = ember::create(random, false, radius, ring ? 1000 : duration);
                    p.active = i < b.emitted;
                }
                return;
            }
    }
    unsigned size() const noexcept {
        unsigned total = 0;
        for (auto &b : slots)
            if (b.active)
                for (auto &p : b.particles)
                    if (p.active)
                        total += p.length() + 1;
        return total;
    }
    [[=hoshino::hot]] void tick() noexcept {
        // Native deviation from AdjustExplosionParticles 24dda0: count only
        // live removals and probe forward if a random slot was already culled.
        int excess = int(size()) - 2500;
        while (excess > 0) {
            bool killed=false;
            for (auto &b : slots) {
                if (!b.active) continue;
                auto start=unsigned(random.between(0,30));
                for (unsigned i=0;i<b.particles.size();++i) {
                    auto &p=b.particles[(start+i)%b.particles.size()];
                    if (!std::exchange(p.active,false)) continue;
                    excess-=int(p.length()+1);
                    killed=true;
                    break;
                }
                if (excess<=0) break;
            }
            if (!killed) break;
        }
        for (auto &b : slots)
            if (b.active) {
                b.active = false;
                for (auto &p : b.particles)
                    if (p.active) {
                        p.age += 10;
                        p.active = p.age < p.lifetime;
                        b.active |= p.active;
                    }
                if (b.ring && b.emitted < 30 && b.particles[b.emitted - 1].age >= 25) {
                    b.particles[b.emitted++].active = true;
                    b.active = true;
                }
            }
    }
    template <class Emit> void draw(float alpha, Emit &&emit, unsigned color = 0) const noexcept {
        for (auto &b : slots)
            if (b.active && b.color == color)
                for (auto &p : b.particles)
                    if (p.active) {
                        auto position = [&](unsigned j) {
                            auto v = ibuki::lerp(p.sample(j + 2), p.sample(j), alpha);
                            return point{b.center.x + p.origin.x + v.x, b.center.y + p.origin.y + v.y,
                                         b.center.z + p.origin.z + v.z};
                        };
                        float fade = 128.f * p.opacity();
                        for (unsigned j = 0; j < p.length(); ++j) {
                            if (fade < 1.f)
                                break;
                            emit(position(j), 2.f, float(unsigned(fade)) / 128.f);
                            fade -= 2.304f;
                        }
                        emit(position(0), 4.f, float(unsigned(128.f * p.opacity())) / 128.f);
                    }
    }
};
}
