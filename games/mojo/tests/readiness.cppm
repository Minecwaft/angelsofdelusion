export module mojo.readiness;
export import std;
import ibuki;
export import mojo.input;
export import hoshino;
export import miyako.ecs;
export import sunna;

export namespace readiness {
enum class scenario { arena, coop, strategy, crowd, replication };
inline constexpr std::array names{"arena", "coop", "strategy", "crowd", "replication"};
struct [[=reisa::soa{}]] Body {
    unsigned x, speed, awake;
};
struct [[=reisa::resource{}]] Random {
    hoshino::rng generator;
};
struct Boost {};
using World = reisa::world<reisa::schema<Body, Random, Boost, miyako::AiState, miyako::AiTransitionEvent4K>>;
inline bool active(const Body &b) noexcept { return b.awake != 0; }
inline void accelerate(Body &b) noexcept { b.speed = (b.speed + 1) & 31; }
inline void coast(Body &b) noexcept { b.speed = (b.speed + 31) & 31; }
using Brain =
    miyako::StateMachine<miyako::State<"Move", miyako::Do<accelerate>, miyako::Transition<"Rest", active>>,
                         miyako::State<"Rest", miyako::Do<coast>, miyako::Transition<"Move", active>>>;
namespace ai {
miyako::compile_fsm<Brain, World, miyako::group<miyako::AiState, Body>, miyako::AiTransitionEvent4K>!();
}
struct [[=sunna::wire{}]] Sample {
    unsigned x, speed;
    bool operator==(const Sample &) const = default;
};
static_assert(sizeof(Sample) == 8 && sizeof(Body) <= 64);
using Grid = ibuki::FlowFieldGrid<32, 32>;
struct Path {
    Grid grid;
    Grid::Scratch scratch;
    Grid::Snapshot snapshot;
};
struct workers {
    std::unique_ptr<hoshino::executor> pool;
    bool parallel_motion{}, parallel_fields{};
};
struct frame {
    scenario mode{};
    World w;
    unsigned n{};
    std::vector<Sample> image;
    std::vector<std::byte> base, decoded, encoded, checkpoint;
    std::array<Path, 4> paths;
    std::size_t sent{};
    explicit frame(World &&world) : w(std::move(world)) {}
    static std::unique_ptr<frame> open(unsigned count, scenario kind) {
        auto world = World::open({.capacity = count, .max_tables = 8});
        if (!world)
            return {};
        auto f = std::make_unique<frame>(std::move(*world));
        f->mode = kind;
        f->n = count;
        f->w.resource<Random>().generator.state = 12345;
        const unsigned stride = kind == scenario::strategy ? 100 : kind == scenario::replication ? 1 : 8;
        for (unsigned i = 0; i < count; ++i)
            if (!f->w.spawn(Body{i % 1024, 1, unsigned(i % stride == 0)}, miyako::AiState{}))
                return {};
        f->image.resize(kind == scenario::coop ? std::min(64u, count) : count);
        f->base.resize(f->image.size() * sizeof(Sample));
        f->decoded.resize(f->base.size());
        f->encoded.resize(hoshino::delta::sparse_bound(f->base.size()));
        // Prewarm the bitset backend before sizing snapshots.
        if (!f->w.insert(f->w.at(0), Boost{}) || !f->w.remove<Boost>(f->w.at(0)))
            return {};
        f->checkpoint.resize(reisa::state_size(f->w) + count + 4096);
        for (auto &path : f->paths)
            for (unsigned i = 0; i < Grid::cell_count; ++i)
                path.grid.terrain[i] = 1 + (i / 64) % 3;
        return f;
    }
    [[=hoshino::hot]] reisa::result<void> decide(unsigned tick) noexcept {
        const unsigned changes = mode == scenario::strategy ? std::max(n / 32, 1u) : 1;
        for (unsigned i = 0; i < changes; ++i) {
            auto id = w.at(w.resource<Random>().generator.below(n));
            if (w.has<Boost>(id)) {
                if (auto r = w.remove<Boost>(id); !r)
                    return std::unexpected(r.error());
            } else if (auto r = w.insert(id, Boost{}); !r)
                return std::unexpected(r.error());
        }
        return ai::step_fused(w, 1.f / 60, tick);
    }
    // The experimental worker barrier can yield. Keep it outside the hot serial step.
    template <class Team, class Probe = std::nullptr_t>
    bool move(const mojo::input_packet &pad, unsigned tick, Team jobs, Probe probe = nullptr) noexcept {
        unsigned force = (pad.held + pad.pressed + pad.axes[0]) & 7;
        if (mode == scenario::crowd) {
            std::array<bool, 4> ready{};
            auto rebuild = [&](unsigned i) noexcept {
                auto &p = paths[i];
                ready[i] =
                    bool(p.grid.rebuild({int((tick + i * 7) % 32), int(4 * i)},
                                        ibuki::FlowTopology::eight_way_weighted, tick, p.scratch, p.snapshot));
            };
            if constexpr (std::is_pointer_v<Team>) {
                if (jobs && jobs->parallel_fields) {
                    if constexpr (std::is_pointer_v<Probe>)
                        jobs->pool->parallel_for(4, [&](unsigned i) { (*probe)([&] { rebuild(i); }); });
                    else
                        jobs->pool->parallel_for(4, rebuild);
                } else
                    for (unsigned i = 0; i < 4; ++i)
                        rebuild(i);
            } else
                for (unsigned i = 0; i < 4; ++i)
                    rebuild(i);
            for (bool ok : ready)
                if (!ok)
                    return false;
        }
        auto advance = [&](auto b, std::size_t count) noexcept {
            for (unsigned i = 0; i < count; ++i) {
                auto x = b.x[i];
                unsigned wind = mode == scenario::crowd ? (paths[x % 4].snapshot.directions[x] & 3u) : 0;
                if (mode == scenario::strategy && !b.awake[i])
                    continue;
                unsigned next = x + b.speed[i] + force + wind;
                if (next >= 1024) {
                    next = 2047 - next;
                    b.speed[i] = 0;
                }
                b.x[i] = next;
            }
        };
        auto query = w.query<reisa::write<Body>>();
        if constexpr (std::is_pointer_v<Team>) {
            if (jobs && jobs->parallel_motion) {
                if constexpr (std::is_pointer_v<Probe>)
                    query.par_each_chunk(*jobs->pool, [&](auto b, std::size_t count) {
                        (*probe)([&] { advance(b, count); });
                    });
                else
                    query.par_each_chunk(*jobs->pool, advance);
            } else
                query.each_chunk(advance);
        } else
            query.each_chunk(advance);
        w.query<reisa::write<Body>, reisa::with<Boost>>().each([](Body &b) { b.speed = (b.speed + 1) & 31; });
        w.advance();
        return true;
    }
    [[=hoshino::hot]] bool step(const mojo::input_packet &pad, unsigned tick) noexcept {
        return decide(tick).has_value() && move(pad, tick, nullptr);
    }
    bool step(const mojo::input_packet &pad, unsigned tick, workers *jobs) noexcept {
        return decide(tick).has_value() && move(pad, tick, jobs);
    }
    [[=hoshino::hot]] bool replicate() noexcept {
        w.query<reisa::read<Body>>().each([&](reisa::entity e, const Body &b) {
            if (e.index() < image.size())
                image[e.index()] = {b.x, b.speed};
        });
        auto flat = std::as_bytes(std::span(image));
        auto bytes = hoshino::delta::sparse_encode(base, flat, encoded);
        if (!bytes || !hoshino::delta::sparse_decode(base, std::span(encoded).first(*bytes), decoded))
            return false;
        sent = *bytes;
        return true;
    }
    auto save() noexcept { return reisa::save_state(w, checkpoint); }
};
inline mojo::input_packet input(unsigned t) {
    return {t & 3, unsigned(t % 11 == 0), unsigned(t % 11 == 1), {std::uint8_t(t * 37), 128, 128, 128}};
}
}
