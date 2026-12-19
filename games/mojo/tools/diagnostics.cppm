export module mojo.diagnostics;
import std;
import hoshino;
import norma;
import mojo.assets;
import mojo.stage;
import mojo.step;
import mojo.audio;
import mojo.reference;
import mojo.video;
import mojo.snapshot;

export namespace mojo_checks {
int probe(const norma::path &image, std::optional<mojo::assets::StageId> id = {}) {
    auto src = mojo::assets::DiscAssetSource::open(image);
    if (!src) {
        std::println("Invalid disc or archive");
        return 1;
    }
    if (id) {
        auto stage = src->load_stage(*id);
        if (!stage) {
            std::println("Revision or stage validation failed");
            return 1;
        }
        std::println("Offline groups {} {} {}, {} resources, {} grid layer(s)", stage->world, stage->environment,
                     stage->group, stage->arena.entries().size(), stage->grid.layers.size());
        std::println("Arena bytes used {} peak {} reserved {}", stage->arena.used_bytes(),
                     stage->arena.peak_bytes(), stage->arena.reserved_bytes());
        if (id->world >= 1 && id->world <= mojo::campaign::golf_world) {
            auto definition = mojo::stage::StageDefinition::decode(*stage);
            if (!definition) {
                std::println("Stage geometry failed at offset {}", definition.error().at);
                return 1;
            }
            auto &d = *definition;
            auto p = d.layout.initial;
            std::println("Spawn {} {} {}   elements {}   rocks {}   vertices {}   triangles {}   collision faces {}",
                         p.x, p.y, p.z, d.layout.elements.size(), d.layout.rocks.size(),
                         d.walls.vertices.size() + d.ground.vertices.size(),
                         (d.walls.indices.size() + d.ground.indices.size()) / 3,
                         d.wall_contacts.faces.size() + d.ground_contacts.faces.size());
        }
        if (stage->objects)
            std::println("{} object set(s)", stage->objects->sets.size());
        else
            std::println("No object child 6");
    } else if (!src->reviewed()) {
        std::println("Unreviewed revision");
        return 1;
    }
    mojo::audio::effects bank;
    if (!bank.decode(*src)) {
        std::println("Effect decoding failed");
        return 1;
    }
    std::println("Reviewed ELF and REZ, {} effects decoded. Offline asset check only.", bank.sounds.size());
    return 0;
}

int videos(const norma::path &path) {
    using namespace mojo::video;
    using namespace norma;
    auto src = mojo::assets::DiscAssetSource::open(path);
    if (!src)
        return 1;
    for (unsigned id : {3800u, 3801u}) {
        auto m = open(*src, id);
        if (!m) {
            std::println("Movie {} parse error {}", id, m.error().at);
            return 1;
        }
        unsigned frames = 0;
        auto status = decoder{}.run(*m, [&](unsigned, bytes) {
            ++frames;
            return signal::next;
        });
        std::println("Movie {}  {} frames  {} PCM frames at {} Hz", id, frames, m->pcm.size() / 2, m->rate);
        if (status != signal::next)
            return 1;
    }
    return 0;
}

int simulate(const norma::path &image, unsigned ticks, std::span<const mojo::reference::run> runs = {},
             std::span<const unsigned> frames = {}, unsigned stage_index = 0) {
    auto src = mojo::assets::DiscAssetSource::open(image);
    if (!src)
        return 1;
    auto board = mojo::sim::board::open(*src);
    if (!board) {
        std::println("Stage setup failed at {}", board.error().at);
        return 1;
    }
    auto w = mojo::sim::start(*board, stage_index);
    mojo::reference::replay replay{runs};
    unsigned contacts = 0, first = 0;
    mojo::sim::TickEvents e{};
    if (!frames.empty())
        std::println("frame,tick,ms,x,y,z,vx,vy,vz,red,yaw,pitch,contact,broken,restart,clear,cue");
    for (unsigned i = 1; i <= ticks; ++i) {
        mojo::input_packet pad{};
        if (!runs.empty()) {
            auto input = replay.take(i);
            if (!input)
                return 1;
            pad = *input;
        }
        mojo::sim::step(w, *board, pad, e);
        if (e.contact) {
            ++contacts;
            if (!first)
                first = i;
        }
        if (!frames.empty()) {
            std::println("{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{}", frames[i - 1], i, w.ms,
                         w.position.x, w.position.y, w.position.z, w.velocity.x, w.velocity.y, w.velocity.z,
                         w.goal.left(), w.yaw, w.pitch, e.contact, e.destroyed.count(), unsigned(e.restarted),
                         unsigned(e.cleared), e.sound);
        } else if (e.destroyed || e.fell)
            std::println("tick {} broken {} cue {}", i, e.destroyed.count(), e.sound);
        if (frames.empty() && e.restarted)
            std::println("tick {} restarted", i);
        if (w.flow == mojo::sim::phase::advance || w.flow == mojo::sim::phase::quit)
            break;
    }
    if (!frames.empty())
        return w.tick == ticks ? 0 : 1;
    auto hash = hoshino::state_hash128(std::as_bytes(std::span(&w, 1)));
    std::println("Active movement probe   tick {} ms {} red {} contacts {} first {}   {:016x}{:016x}", w.tick,
                 w.ms, w.goal.left(), contacts, first, hash.hi, hash.lo);
    std::println("Ball {} {} {} velocity {} {} {}   {}", w.position.x, w.position.y, w.position.z, w.velocity.x,
                 w.velocity.y, w.velocity.z,
                 e.fell      ? "fall"
                 : e.cleared ? "last block"
                             : "active");
    return 0;
}
int capture(const norma::path &file, const norma::path &alignment, const norma::path *image = nullptr,
            bool trace = false) {
    using namespace mojo::reference;
    auto data = norma::open_file(file).and_then([](auto src) { return src.materialize(64u << 20); });
    auto raw = norma::open_file(alignment).and_then([](auto src) { return src.materialize(1u << 20); });
    if (!data || !raw || raw->empty()) {
        std::println("Cannot read movie or frame map within limits");
        return 1;
    }
    auto frames = frame_map({reinterpret_cast<const char *>(raw->data()), raw->size()});
    if (!frames) {
        std::println("Invalid frame list");
        return 1;
    }
    auto runs = convert(*data, *frames);
    if (!runs) {
        std::println(
            "{}", match (runs.error()) {
                case error::header => "Invalid recording header";
                case error::length => "Invalid recording length";
                case error::alignment => "Frame outside recording or out of order";
                case error::capacity => "Invalid tick count";
            });
        return 1;
    }
    if (image)
        return simulate(*image, unsigned(frames->size()), *runs,
                        trace ? std::span<const unsigned>(*frames) : std::span<const unsigned>{});
    std::println("tick length first_frame held lx ly rx ry port1_hex");
    for (auto &r : *runs) {
        auto p = packet(r.data, 0);
        std::print("{} {} {} {:04x}", r.tick, r.length, (*frames)[r.tick], p.held);
        for (auto a : p.axes)
            std::print(" {}", a);
        std::print(" ");
        for (auto b : r.data)
            std::print("{:02x}", b);
        std::println();
    }
    return 0;
}

int compare_state(const norma::path &image, const norma::path &file) {
    auto src = mojo::assets::DiscAssetSource::open(image);
    if (!src)
        return 1;
    auto state = mojo::snapshot::load(*src, file);
    if (!state) {
        std::println("Mismatch at {:#x}", state.error().at);
        return 1;
    }
    mojo::snapshot::summary(*state);
    std::println("Matched disc grid and {} surviving block positions. No timing inference.",
                 state->surviving.size());
    using namespace mojo::sim;
    std::println("Projected {} actor centers   max error {} original pixels", state->landmarks,
                 state->landmark_error);
    if (!state->landmarks || !(state->landmark_error <= 1.f))
        return 1;
    std::println("Marble sparks {} x {}   max position error {}   halo radius error {}",
                 state->sparks.count, state->sparks.samples, state->orbit_error, state->halo_error);
    if (!(state->orbit_error <= .01f && state->halo_error <= .01f))
        return 1;
    if (!state->stars.empty()) {
        std::println("Infusers {}   max spark head error {}", state->stars.size(), state->star_error);
        if (!(state->star_error < .01f))
            return 1;
    }
    if (state->burst_count) {
        std::println("Red bursts {}/{}   trail samples {}   max position error {}   fade error {}",
                     state->matched_bursts, state->burst_count, state->samples, state->trail_error,
                     state->fade_error);
        if (state->matched_bursts != state->burst_count || state->trail_error > .01f ||
            state->fade_error > .00001f)
            return 1;
    }
    auto &sample = state->floor;
    if (!sample.current) {
        std::println("No current floor sample. Skipping collision comparison.");
        return 0;
    }
    auto assets = src->load_stage({state->group == 52 ? 0u : 1u, state->level});
    if (!assets)
        return 1;
    auto stage = mojo::stage::StageDefinition::decode(*assets);
    if (!stage)
        return 1;
    World w{};
    w.position = sample.previous + sample.incoming * ratio;
    w.velocity = sample.incoming;
    w.grounded = 1; // Continuous contact hypothesis, not a recovered prior tick.
    contact c{};
    query(w.position, stage->wall_contacts, 26, c);
    query(w.position, stage->ground_contacts, 27, c);
    TickEvents e{};
    respond(w,w, c, e);
    float center = std::sqrt(squared(w.position - state->ball));
    float normal = std::sqrt(squared(c.normal - sample.normal));
    float speed = std::abs(w.speed - sample.speed);
    std::println("Continuous floor hypothesis, actor {} errors center {} normal {} speed {}", e.contact,
                 center, normal, speed);
    bool match_floor = e.contact == 27 && center <= radius * .01f && normal <= .001f && speed <= .001f;
    if (state->controls) {
        float velocity = std::sqrt(squared(w.velocity - state->velocity));
        std::println("Outgoing velocity error {}", velocity);
        match_floor &= velocity <= .001f;
    } else
        std::println("Controls inactive, skipping outgoing velocity.");
    if (state->group != 52 && state->controls && sample.coasting &&
        std::hypot(sample.incoming.x, sample.incoming.y) > 1.f) {
        point v = sample.incoming;
        float heading = 0;
        control(v, {}, state->yaw, heading);
        float error = std::abs(std::remainder(heading - sample.heading, 360.f));
        std::println("Neutral stick heading error {} degrees", error);
        match_floor &= error <= .01f;
    }
    return match_floor ? 0 : 1;
}
}
