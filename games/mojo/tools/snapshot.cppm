export module mojo.snapshot;
import std;
import hoshino;
import norma;
import hoshino.zip;
import mojo.assets;
import mojo.stage;
import mojo.effects;

export namespace mojo::snapshot {
using namespace norma;
using namespace mojo::stage;
struct actor {
    unsigned address, draw, update;
    point center;
    std::array<float, 4> rotation{0, 0, 0, 1};
};
struct floor_sample {
    point previous{}, incoming{}, normal{};
    float speed{};
    bool current{}, coasting{};
    float heading{};
};
struct observation {
    std::vector<actor> list;
    std::vector<unsigned> surviving;
    unsigned group, controls;
    std::array<unsigned, 5> counts;

    unsigned level, actors, ms, target, delta, complete, red, ice;
    point initial, ball, velocity, camera;
    float zoom, pitch, yaw;
    unsigned music{};
    float used{};
    unsigned spent{}, entry_spent{};
    point follow{};
    float entry_yaw{}, target_pitch{}, target_zoom{};
    bool inherited_camera{};
    floor_sample floor{};
    marble_effect sparks{};
    float orbit_error{}, halo_error{}, star_error{};
    std::vector<effects::star_orbit> stars;
    point environment_angles{};
    effects::rotation belt{};
    float roll{}, landmark_error{};
    unsigned landmarks{};
    std::array<unsigned char, 64> breaking{};
    effects::explosions bursts{};
    unsigned burst_count{}, matched_bursts{}, samples{};
    float trail_error{}, fade_error{};
    unsigned render_frame{},frame_ticks{},last_vblanks{};
};
inline result<observation> inspect(bytes ee, bytes elf, bytes grid, const StageDefinition &d) {
    if (ee.size() != 32u * 1024 * 1024 || elf.size() != 940252 || (grid.size() != 1196 && grid.size() != 2136))
        return fail(error_code::invalid_extent, operation::decode);
    // Only the reviewed SLUS_207.41 has this file-to-EE mapping and ABI.
    for (auto [first, last] : {std::pair{0x240010, 0x2402c0}, {0x241a90, 0x2426c0}, {0x24e720, 0x24ed10}})
        if (std::memcmp(ee.data() + first, elf.data() + first - 0x200000 + 0x100, last - first))
            return fail(error_code::checksum_mismatch, operation::decode, first);
    auto u = [&](unsigned i) { return hoshino::load_le<unsigned>(ee, i); };
    auto f = [&](unsigned i) { return hoshino::load_le<float>(ee, i); };
    auto xyz = [&](unsigned i) { return hoshino::load_le<point>(ee, i); };
    bool title = d.group == 52;
    observation o{{},
                  {},
                  d.group,
                  u(0x2939e4),
                  {},
                  u(0x293a7c),
                  u(0x293430),
                  u(0x2936ac),
                  u(0x293970),
                  u(0x293b58),
                  u(0x293a00),
                  u(0x29ed70),
                  u(0x29ed80),
                  xyz(0x29d480),
                  {},
                  {},
                  {f(0x293ba4), f(0x293ba0), f(0x293b9c)},
                  f(0x293b98),
                  f(0x293b94),
                  f(0x293b8c)};
    // RenderDoneScreen copies renderStats after the vblank wake. Slot 4
    // counts interrupts since the preceding reset, not elapsed milliseconds.
    o.render_frame=u(0x293b14);
    o.frame_ticks=u(0x293b5c);
    o.last_vblanks=u(0x345800);
    // LoadGridResource 241a90 replaces the target yaw every stage. Pitch and zoom
    // carry over except at level one or after a file load.
    o.entry_yaw = f(0x29e0b4);
    o.target_pitch = f(0x29e0cc);
    o.target_zoom = f(0x29e0d8);
    o.inherited_camera = !title && (o.target_pitch != d.layout.pitch || o.target_zoom != d.layout.zoom);
    if (!title && (xyz(0x29e0a0) != d.layout.flyby || f(0x29e0ac) != d.layout.flyby_pitch ||
                   f(0x29e0b8) != d.layout.flyby_zoom || !std::isfinite(o.entry_yaw) ||
                   f(0x29e0d4) != d.layout.yaw || (d.group == 102 && o.inherited_camera)))
        return fail(error_code::inconsistent_metadata, operation::decode, 0x29e0a0);
    for (unsigned i = 0; i < 4; ++i) {
        if (xyz(0x29c1e0 + 16 * i) != d.layout.lights.color[i])
            return fail(error_code::inconsistent_metadata, operation::decode, 0x29c1e0 + 16 * i);
        if (i < 3) {
            point dir{f(0x29c220 + 4 * i), f(0x29c230 + 4 * i), f(0x29c240 + 4 * i)};
            if (dir != d.layout.lights.direction[i])
                return fail(error_code::inconsistent_metadata, operation::decode, 0x29c220 + 4 * i);
        }
    }
    o.roll = f(0x293b90);
    if (!std::isfinite(o.roll))
        return fail(error_code::invalid_record, operation::decode, 0x293b90);
    o.environment_angles = xyz(0x28c120);
    o.belt = hoshino::load_le<effects::rotation>(ee, 0x28c200);
    float belt_norm = 0;
    for (auto q : o.belt)
        belt_norm += q * q;
    if (!finite(o.environment_angles) || xyz(0x29c080) != d.layout.environment_rate ||
        !(belt_norm > .9f && belt_norm < 1.1f))
        return fail(error_code::inconsistent_metadata, operation::decode, 0x29c080);
    o.music = u(0x29358c);
    o.used = f(0x311cfc);
    float spent = f(0x311ce0), entry = f(0x3007d0);
    if (!(spent >= 0 && spent <= 420000 && entry >= 0 && entry <= 420000) || u(0x293948) != 420000 ||
        u(0x29393c) != 26 || u(0x2936a4) != 12)
        return fail(error_code::inconsistent_metadata, operation::decode, 0x311ce0);
    o.spent = unsigned(spent);
    o.entry_spent = unsigned(entry);
    o.follow = xyz(0x345720);
    if (!finite(o.follow) || !(o.used >= 0 && o.used <= 12))
        return fail(error_code::invalid_record, operation::decode, 0x311cfc);
    if (u(0x293a70) != unsigned(!title) || o.level < 1 || o.level > 2 || d.group != (title ? 51 : 101) + o.level ||
        u(0x29355c) != (d.group << 16) || u(0x2939d0) != 0 || o.complete > 1 || o.initial != d.layout.initial ||
        !finite(o.camera) || !std::isfinite(o.zoom) || !std::isfinite(o.pitch) || !std::isfinite(o.yaw))
        return fail(error_code::invalid_record, operation::decode, 0x29355c);
    auto found = std::ranges::search(ee, grid);
    if (found.empty() || !std::ranges::search(found.begin() + 1, ee.end(), grid.begin(), grid.end()).empty())
        return fail(error_code::checksum_mismatch, operation::decode, 7);
    constexpr unsigned stride = 0xf10, capacity = 500;
    unsigned base = u(0x293aa8), a = u(0x293aa0), last = 0;
    if (!base || base % 16 || base > ee.size() - capacity * stride || u(0x293434) != capacity ||
        o.actors > capacity)
        return fail(error_code::invalid_record, operation::decode, 0x293aa8);
    auto camera = effects::view_basis::from(o.yaw, o.roll, o.pitch);
    std::array<bool, capacity> seen{};
    unsigned balls = 0, rocks = 0, walls = 0, floors = 0, lights = 0, blocks = 0, satellites = 0;
    auto &layout = d.layout.elements;
    auto skip_removed = [&] {
        while (blocks < layout.size() && layout[blocks].kind == 1)
            ++blocks;
    };
    for (unsigned i = 0; i < o.actors; ++i) {
        unsigned slot = (a - base) / stride;
        if (a < base || (a - base) % stride || slot >= capacity || seen[slot])
            return fail(error_code::invalid_record, operation::decode, a);
        seen[slot] = true;
        auto pos = xyz(a + 0x4c);
        if (!finite(pos))
            return fail(error_code::invalid_record, operation::decode, a + 0x4c);
        o.list.push_back({a, u(a + 0x20c), u(a + 0x214), pos});
        // DrawMoonRockActor and the marble use the orientation at actor + 0x340.
        auto &entry = o.list.back();
        if (entry.draw == 0x248a30 || entry.draw == 0x252310) {
            entry.rotation = hoshino::load_le<std::array<float, 4>>(ee, a + 0x340);
            float norm = 0;
            for (float v : entry.rotation)
                norm += v * v;
            if (!(norm > .9f && norm < 1.1f))
                return fail(error_code::invalid_record, operation::decode, a + 0x340);
        }
        if (entry.draw == 0x252310 || entry.draw == 0x275a20 || entry.draw == 0x275780) {
            // ComputeActorXform stores view * model at +640. Compare the
            // transformed local origin in GS 12.4 screen coordinates.
            auto projected = camera.project(pos, o.camera, o.zoom);
            auto saved = hoshino::load_le<std::array<float, 4>>(ee, a + 640 + 48);
            for (float element : saved)
                if (!std::isfinite(element))
                    return fail(error_code::invalid_record, operation::decode, a + 640 + 48);
            if (saved[3] > 0 && std::abs(saved[0]) <= 5120.f * saved[3] &&
                std::abs(saved[1]) <= 3584.f * saved[3]) {
                if (!finite(projected) || projected.z <= 0)
                    return fail(error_code::invalid_record, operation::decode, a + 640);
                float dx = 320.f * projected.x / projected.z - saved[0] / saved[3] / 16.f;
                float dy = 224.f * projected.y / projected.z - saved[1] / saved[3] / 16.f;
                float distance = std::hypot(dx, dy);
                if (!std::isfinite(distance))
                    return fail(error_code::invalid_record, operation::decode, a + 640 + 48);
                o.landmark_error = std::max(o.landmark_error, distance);
                ++o.landmarks;
            }
        }
        switch (u(a + 0x20c)) {
        case 0x254ad0: {
            while (blocks < layout.size() && layout[blocks].kind == 1)
                ++blocks;
            unsigned star = u(a + 280);
            if (u(a + 0x214) != 0x254b10 || blocks >= layout.size() || layout[blocks].center != pos ||
                layout[blocks].kind != 17u + std::to_integer<unsigned>(ee[a + 5]) ||
                !star || star > ee.size() - 5340 || u(star) != a)
                return fail(error_code::invalid_record, operation::decode, a);
            ++blocks;
            auto &effect = o.stars.emplace_back();
            effect.pulse = effect.previous = f(a + 360);
            float radius = f(star + 5332), delta = f(star + 5336);
            if (!(effect.pulse >= 0 && effect.pulse <= 360 && radius >= 15 && radius <= 40 && std::abs(delta)==1))
                return fail(error_code::invalid_record, operation::decode, star);
            // Reverse the six shared radius updates. Check the head independently of the stored trail.
            for (unsigned k = 6; k--;) {
                unsigned path = star + 4 + 888*k;
                auto angles = xyz(path), saved = xyz(path + 32);
                auto count = u(path + 12), offset = u(path + 848) - (path + 48);
                if (!finite(angles) || !finite(saved) || angles.x < 0 || angles.x > 360 ||
                    count > 50 || offset % 16 || offset >= 800 || (k != 5 && count != effect.samples))
                    return fail(error_code::invalid_record, operation::decode, path);
                auto p = effects::star_orbit::head(angles.x, angles.y, angles.z, radius);
                o.star_error = std::max(o.star_error, std::hypot(p.x-saved.x,p.y-saved.y,p.z-saved.z));
                effect.samples = count;
                for (unsigned j=0; j<count; ++j) {
                    auto q = xyz(path + 48 + 16*((offset/16+j)%50));
                    if (!finite(q))
                        return fail(error_code::invalid_record, operation::decode, path);
                    effect.paths[k].trail[j] = q;
                }
                radius -= delta;
                if (radius == 15 || radius == 40)
                    delta = -delta;
            }
            ++satellites;
            break;
        }
        case 0x252310:
            if (a != u(0x3009f0) || u(a + 0x214) != 0x24edf0)
                return fail(error_code::invalid_record, operation::decode, a);
            o.ball = pos;
            o.velocity = xyz(a + 28);
            if (!finite(o.velocity) || f(0x301190) != 19.19999885559082f || f(0x293b54) != .5f || o.delta != 17)
                return fail(error_code::invalid_record, operation::decode, 0x301190);
            o.floor.speed = f(a + 68);
            ++balls;
            break;
        case 0x248a30:
            ++rocks;
            break;
        case 0x248700:
            ++walls;
            break;
        case 0x248590:
            // gCollisionInfo can still describe an earlier tick. Require the
            // winning floor actor and corrected center before using its payload.
            o.floor.current = u(0x29e140) == a && u(0x29e168) == 27;
            ++floors;
            break;
        case 0x248530:
            ++lights;
            break;
        case 0x275a20:
        case 0x275780: {
            while (blocks < layout.size() && layout[blocks].center != pos && layout[blocks].kind == 1)
                ++blocks;
            if (blocks >= layout.size() || layout[blocks].center != pos ||
                (layout[blocks].kind == 5) != (u(a + 0x20c) == 0x275780))
                return fail(error_code::invalid_record, operation::decode, a + 0x4c);
            auto kind = layout[blocks].kind;
            if (kind == 1 && ee[a + 508] == std::byte{2}) {
                auto angle = f(a + 100);
                if (blocks >= o.breaking.size() || !(angle >= 0 && angle <= 300) || std::fmod(angle, 20.f) != 0)
                    return fail(error_code::invalid_record, operation::decode, a + 100);
                unsigned steps = unsigned(angle / 20);
                auto scale = xyz(a + 228);
                if (!finite(scale) || scale.x != scale.y || scale.y != scale.z ||
                    std::abs(scale.x - std::pow(.85f, float(steps))) > .00001f)
                    return fail(error_code::inconsistent_metadata, operation::decode, a + 228);
                o.breaking[blocks] = steps + 1;
            }
            if (kind >= 1 && kind <= 5)
                ++o.counts[kind - 1];
            o.surviving.push_back(blocks++);
            break;
        }
        default:
            return fail(error_code::invalid_record, operation::decode, a + 0x20c);
        }
        last = a;
        a = u(a + 0x224);
    }
    skip_removed();
    for (unsigned k = 0; k < 5; ++k)
        if (o.counts[k] != u(0x29ed70 + 4 * k))
            return fail(error_code::inconsistent_metadata, operation::decode, 0x29ed70 + 4 * k);
    // The game stores a pointer to the newest entry in each 50-point ring.
    // Validate against the fixed SLUS ball record before following any pointer.
    if (balls != 1)
        return fail(error_code::invalid_record, operation::decode, 0x3009f0);
    auto &fx = o.sparks;
    fx.pulse = f(u(0x3009f0) + 360);
    if (!(fx.pulse >= 0 && fx.pulse <= 360))
        return fail(error_code::invalid_record, operation::decode, 0x3009f0);
    for (unsigned i = 0; i < fx.count; ++i) {
        auto angle = f(0x3011a8 + 888 * i);
        if (!(angle >= 0 && angle <= 360))
            return fail(error_code::invalid_record, operation::decode, 0x3011a8 + 888 * i);
        fx.angles[i] = angle;
    }
    fx.reconstruct();
    o.halo_error = std::abs(f(0x3009f0 + 453 * 4 + 16) - marble_effect::halo(fx.pulse));
    for (unsigned i = 0; i <= fx.count; ++i) {
        unsigned base = i == fx.count ? 0x3009f0 + 36 : 0x3011a8 + 888 * i;
        auto count = u(base + 12), offset = u(base + 848) - (base + 48);
        if (count > fx.length || (count && (offset % 16 || offset >= 16 * fx.length)))
            return fail(error_code::invalid_record, operation::decode, base);
        if (i == fx.count)
            fx.center_count = count;
        else if (!i)
            fx.samples = count;
        else if (count != fx.samples)
            return fail(error_code::inconsistent_metadata, operation::decode, base);
        for (unsigned j = 0; j < count; ++j) {
            auto p = xyz(base + 48 + 16 * ((offset / 16 + j) % fx.length));
            if (!finite(p))
                return fail(error_code::invalid_record, operation::decode, base);
            if (i == fx.count)
                fx.centers[j] = p;
            else if (j + 3 <= count || count == fx.length) {
                auto q = fx.trails[i][j];
                o.orbit_error = std::max(o.orbit_error, std::hypot(p.x - q.x, p.y - q.y, p.z - q.z));
            }
        }
    }
    // Rewind the captured RNG per explosion to predict 150 draws independently of culling.
    for (unsigned i = 0; i < 15; ++i) {
        unsigned address = 0x29ed90 + i * 26660;
        if (!u(address + 26640) || u(address + 26644) != 0 || u(address + 26648) != 1 || u(address + 26652) != 0 ||
            u(address + 26656) != 29)
            continue;
        ++o.burst_count;
        if (u(0x28a6a8) != 0x28a3b8)
            continue;
        auto seed = hoshino::load_le<std::uint64_t>(ee, 0x28a3b8 + 168);
        for (unsigned back = 0; back < 16384; ++back) {
            seed = (seed - 1) * 0xc097ef87329e28a5ull;
            effects::random_sequence r{seed};
            if (std::abs(r.between(250, 500) - f(address + 852)) > .001f ||
                std::abs(r.between(250, 500) - f(address + 856)) > .001f)
                continue;
            auto &burst = o.bursts.slots[i];
            auto center = xyz(address + 16);
            if (!finite(center))
                return fail(error_code::invalid_record, operation::decode, address);
            r.state = seed;
            burst.start(center, r, false);
            for (unsigned k = 0; k < 30; ++k) {
                auto a = address + k * 888;
                auto &spark = burst.particles[k];
                spark.age = u(a + 872);
                spark.active = u(a + 884) != 0;
                unsigned cursor = u(a + 848) - (a + 48);
                if (spark.age > 1500 || spark.age % 10 || spark.lifetime != u(a + 868) || cursor >= 800 ||
                    cursor % 16 || spark.length() != u(a + 12) || xyz(a + 16) != center || f(a + 876) != 800.f ||
                    (spark.active && spark.age >= spark.lifetime) || !std::isfinite(f(a + 880)))
                    return fail(error_code::inconsistent_metadata, operation::decode, a);
                auto head = xyz(a + 32);
                if (!finite(head))
                    return fail(error_code::invalid_record, operation::decode, a);
                auto v = spark.offset(spark.age);
                o.trail_error = std::max(o.trail_error, std::hypot(v.x - head.x, v.y - head.y, v.z - head.z));
                if (spark.age)
                    o.fade_error = std::max(o.fade_error, std::abs(spark.opacity() - f(a + 880)));
                for (unsigned j = 0; j < spark.length(); ++j) {
                    auto original = xyz(a + 48 + 16 * ((cursor / 16 + j) % 50));
                    if (!finite(original))
                        return fail(error_code::invalid_record, operation::decode, a);
                    // Expiry updates the head but clears active before DrawSpark
                    // appends its two samples. Budget-culling leaves age unchanged.
                    auto v = spark.sample(j + (spark.age >= spark.lifetime ? 2u : 0u));
                    o.trail_error =
                        std::max(o.trail_error, std::hypot(v.x - original.x, v.y - original.y, v.z - original.z));
                    ++o.samples;
                }
            }
            ++o.matched_bursts;
            break;
        }
    }
    o.floor.current &= xyz(0x29e144) == o.ball;
    if (o.floor.current) {
        o.floor.previous = xyz(0x301180);
        o.floor.incoming = xyz(0x29e150);
        o.floor.normal = xyz(0x29e15c);
        // Single player, neutral filtered stick and no active turbo or brake.
        o.floor.heading = f(0x301198);
        o.floor.coasting =
            u(0x3009fc) == 0 && !f(0x3458d8) && !f(0x3458dc) && !u(0x301148) && !u(0x30114c) && !u(0x311cf8);
        if (!finite(o.floor.previous) || !finite(o.floor.incoming) || !finite(o.floor.normal) ||
            !std::isfinite(o.floor.speed) || !std::isfinite(o.floor.heading))
            return fail(error_code::invalid_record, operation::decode, 0x29e140);
    }
    if (a || last != u(0x293a98) || blocks != layout.size() || balls != 1 || rocks != (title ? 0 : 3) ||
        satellites != (title ? 4 : 0) || walls != 1 || floors != 1 || lights != 1)
        return fail(error_code::invalid_record, operation::decode, 0x293aa0);
    return o;
}
inline result<observation> decode(assets::DiscAssetSource &src, bytes ee) {
    if (ee.size() != 32u << 20)
        return fail(error_code::invalid_extent, operation::decode);
    auto elf = (src.reviewed()??).materialize(1u << 20)??;
    unsigned world = hoshino::load_le<unsigned>(ee, 0x293a70), level = hoshino::load_le<unsigned>(ee, 0x293a7c);
    if (world > 1 || !level || level > (world ? 2 : 1))
        return fail(error_code::invalid_record, operation::decode, 0x293a7c);
    auto stage = src.load_stage({world, level})??;
    auto definition = StageDefinition::decode(stage)??;
    auto grid = stage.arena.view(stage.arena.find({stage.group, 7})??)??;
    auto result = inspect(ee, elf, grid, definition)??;
    if (result.inherited_camera) {
        auto first = src.load_stage({world, 1})??;
        auto origin = StageLayout::parse(first.grid)??;
        if (result.target_pitch != origin.pitch || result.target_zoom != origin.zoom)
            return fail(error_code::inconsistent_metadata, operation::decode, 0x29e0cc);
    }
    return result;
}
inline result<observation> load(assets::DiscAssetSource &src, const path &file, bool members = false) {
    auto archive = (open_file(file)??).materialize(128u << 20)??;
    // hoshino.zip reports its own failures; surface them as Norma archive errors.
    auto archived = [](hoshino::zip::failure f) { return failure{error_code::invalid_record, operation::archive, f.at}; };
    auto zip = hoshino::zip::view::parse(archive).transform_error(archived)??;
    auto version = (zip.find("PCSX2 Savestate Version.id").transform_error(archived)??).unpack(36).transform_error(archived)??;
    if (version.size() != 36 || text_view(version).substr(4, 8) != "v2.9.226")
        return fail(error_code::unsupported_format, operation::decode);
    if (members)
        for (auto &m : zip.members) {
            auto data = m.unpack(32u << 20).transform_error(archived)??;
            std::println("{:32} {:10} bytes  CRC32 {:08x}", m.name, data.size(), m.checksum);
        }
    auto ee = (zip.find("eeMemory.bin").transform_error(archived)??).unpack(32u << 20).transform_error(archived)??;
    return decode(src, ee);
}
inline void summary(const observation &o) {
    std::println("World {} stage {} group {} actors {} red {} ice {} completed {} controls {}",
                 o.group != 52 ? 1 : 0, o.level, o.group, o.actors, o.red, o.ice, o.complete, o.controls);
    std::println("Timer {} ms   target {}   updateRate {}", o.ms, o.target, o.delta);
    std::println("Initial {} {} {}   ball {} {} {}", o.initial.x, o.initial.y, o.initial.z, o.ball.x, o.ball.y,
                 o.ball.z);
    std::println("Velocity {} {} {}   radius 19.2   updateRatio 0.5", o.velocity.x, o.velocity.y, o.velocity.z);
    std::println("Camera {} {} {}   zoom {} pitch {} yaw {}", o.camera.x, o.camera.y, o.camera.z, o.zoom, o.pitch,
                 o.yaw);
}
inline result<void> report(const path &image, const path &file, std::string_view mode = "--ee") {
    auto src = DiscAssetSource::open(image)??;
    if (mode == "--ee") {
        auto data = (open_file(file)??).materialize(32u << 20)??;
        summary(decode(src, data)??);
        return {};
    }
    if (mode != "--summary" && mode != "--actors" && mode != "--members" && mode != "--camera" &&
        mode != "--globals")
        return fail(error_code::invalid_argument, operation::decode);
    auto o = load(src, file, mode == "--members")??;
    summary(o);
    if (mode == "--camera")
        std::println("oyCameras target {} {} {}   offset from marble {} {} {}", o.follow.x, o.follow.y, o.follow.z,
                     o.follow.x - o.ball.x, o.follow.y - o.ball.y, o.follow.z - o.ball.z);
    if (mode == "--camera" && o.group != 52)
        std::println("Flyby end yaw {}   target pitch {} zoom {}   {}", o.entry_yaw, o.target_pitch, o.target_zoom,
                     o.inherited_camera ? "carried from stage 1" : "current grid");
    if (mode == "--globals") {
        std::println("Render frame {}   frameTicks {}   last vblanks {}",o.render_frame,o.frame_ticks,o.last_vblanks);
        std::println("Energy spent {}   stage entry {}   elapsed {}", o.spent, o.entry_spent, o.ms);
        std::println("backgroundMusicRSID {}   turbo used {}   color counts {} {} {} {} {}", o.music, o.used,
                     o.counts[0], o.counts[1], o.counts[2], o.counts[3], o.counts[4]);
    }
    if (mode == "--actors") {
        std::println("Address    Draw       Update              X            Y            Z");
        for (auto a : o.list)
            std::println("{:08x}   {:08x}   {:08x}   {:10.3f}   {:10.3f}   {:10.3f}", a.address, a.draw, a.update,
                         a.center.x, a.center.y, a.center.z);
    }
    return {};
}
inline result<void> compare(const path &image, const path &before, const path &after) {
    auto src = DiscAssetSource::open(image)??;
    auto a = load(src, before)??;
    auto b = load(src, after)??;
    summary(a);
    summary(b);
    if (a.group != b.group)
        return fail(error_code::invalid_argument, operation::decode);
    for (auto id : a.surviving)
        if (!std::ranges::contains(b.surviving, id))
            std::println("Removed layout block {}", id);
    for (auto id : b.surviving)
        if (!std::ranges::contains(a.surviving, id))
            std::println("Added layout block {}", id);
    return {};
}
}
