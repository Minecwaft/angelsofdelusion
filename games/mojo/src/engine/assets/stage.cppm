export module mojo.stage;
import std;
import hoshino;
import norma;
import sunna;
import ibuki;
import mojo.assets;

export namespace mojo::stage {
using namespace norma;
using hoshino::reflection::all_finite;
using namespace mojo::assets;
// NormalizeAngle 21db70. Input and camera angles are bounded to two revolutions.
inline float wrap(float angle) noexcept { return ibuki::wrap_degrees(angle); }
using ibuki::shortest_arc;
// Replicated positions and velocities: ibuki's wire-record float triple.
using point = ibuki::vec3;
using ibuki::finite;
// InitTrigTables 21dc70 accumulates single-precision radians. Sin and Cos
// truncate the degree index. Preserve that rounding at original tick boundaries.
struct marble_effect {
    static constexpr unsigned count = 7, length = 50;
    static constexpr float advance = 14.4f * .5f;
    static constexpr auto circle = [] {
        std::array<point, 360> values{};
        float radians = 0;
        for (auto &p : values) {
            p = {std::cos(radians), std::sin(radians), 0};
            radians += std::bit_cast<float>(0x3c8efa35u);
        }
        return values;
    }();
    static point orbit(unsigned i, float phase, float radius = 28.49f) noexcept {
        // InitializeBallSparks 24ed10 and UpdateBallParticles 24c630.
        // Compose the Y rotation first, then X. Offsets follow the current center.
        constexpr float k = .7071067811865475f;
        float sx = i == 1 || i == 3 ? k : i == 4 || i == 6 ? -k : 0.f;
        float sy = i == 2 || i == 3 ? k : i == 5 || i == 6 ? -k : 0.f;
        auto p = circle[unsigned(phase) % 360];
        float x = p.x * radius, y = p.y * radius;
        float cx = sx ? k : 1.f, cy = sy ? k : 1.f;
        return {x * cy, y * cx + x * sy * sx, y * sx - x * sy * cx};
    }
    static float halo(float angle) noexcept { return 36.4f + 2.f * circle[unsigned(angle) % 360].x; }
    std::array<float, count> angles{0, 180, 90, 270, 180, 90, 270};
    float pulse{}, previous_pulse{};
    // One extra tick is retained for uncapped interpolation. The center trail
    // is world-space, while the seven orbit trails are local to the moving ball.
    std::array<point, length + 1> centers{};
    std::array<std::array<point, length + 3>, count> trails{};
    unsigned samples{}, center_count{};
    void tick(point center, float radius = 28.49f) noexcept {
        auto next = [](float a) {
            a += advance;
            return a > 360.f ? a - 360.f : a;
        };
        previous_pulse = pulse;
        pulse = next(pulse);
        std::move_backward(centers.begin(), centers.end() - 1, centers.end());
        centers[0] = center;
        center_count = std::min(length, center_count + 1);
        for (unsigned i = 0; i < count; ++i) {
            auto &trail = trails[i];
            angles[i] = next(angles[i]);
            auto head = orbit(i, angles[i], radius);
            std::move_backward(trail.begin(), trail.end() - 3, trail.end());
            for (unsigned j = 0; j < 3; ++j)
                trail[j] = ibuki::lerp(head, trail[3], j / 3.f);
        }
        samples = std::min(length, samples + 3);
    }
    // Cold reference comparison reconstructs the orbit from phase alone.
    void reconstruct() noexcept {
        for (unsigned i = 0; i < count; ++i) {
            auto at = [&](unsigned age) {
                float a = angles[i] - advance * age;
                return orbit(i, a < 0 ? a + 360.f : a);
            };
            for (unsigned j = 0; j < trails[i].size(); ++j)
                trails[i][j] = ibuki::lerp(at(j / 3), at(j / 3 + 1), float(j % 3) / 3);
        }
        previous_pulse = pulse;
    }
};
struct [[=hoshino::packed{140, 4}]] face {
    point center;
    float radius_squared;
    point normal;
    float distance;
    point edge[3], corners[3], original[3];
};
static_assert(sizeof(face) == 140);
// Decoders own their buffers. A mounted table borrows immutable data for the
// lifetime of the mapping. Only decoder and fixture code gets mutable access.
template<class T> class table {
    std::vector<T> storage;
    std::span<const T> mapped;
  public:
    using value_type=T;
    table()=default;
    explicit table(std::size_t n):storage(n){}
    table(std::initializer_list<T> init):storage(init){}
    table(std::vector<T> data):storage(std::move(data)){}
    void bind(std::span<const T> data) noexcept pre(storage.empty()) { mapped=data; }
    std::span<const T> view() const noexcept {
        return mapped.data()?mapped:std::span<const T>(storage);
    }
    auto &owned() noexcept pre(!mapped.data()) { return storage; }
    auto size() const noexcept { return view().size(); }
    bool empty() const noexcept { return view().empty(); }
    const T *data() const noexcept { return view().data(); }
    auto begin() const noexcept { return view().begin(); }
    auto end() const noexcept { return view().end(); }
    const T &operator[](std::size_t i) const noexcept { return view()[i]; }
    const T &front() const noexcept { return view().front(); }
    const T &back() const noexcept { return view().back(); }
    T *data() noexcept { return owned().data(); }
    auto begin() noexcept { return owned().begin(); }
    auto end() noexcept { return owned().end(); }
    T &operator[](std::size_t i) noexcept { return owned()[i]; }
    T &front() noexcept { return owned().front(); }
    T &back() noexcept { return owned().back(); }
    void reserve(std::size_t n) { owned().reserve(n); }
    void resize(std::size_t n) { owned().resize(n); }
    void push_back(T v) { owned().push_back(std::move(v)); }
    void clear() { owned().clear(); }
};
class help_text {
    std::string storage;
    std::string_view mapped;
  public:
    void bind(std::string_view v) noexcept { mapped=v; }
    help_text &operator=(std::string_view s) { storage=s; mapped={}; return *this; }
    operator std::string_view() const noexcept { return mapped.data()?mapped:std::string_view(storage); }
    bool empty() const noexcept { return mapped.empty() && storage.empty(); }
};
struct CollisionGeometry {
    point center{};
    float radius_squared{};
    table<face> faces;
    static result<CollisionGeometry> parse(bytes data) {
        if (data.size() < 32)
            return fail(error_code::invalid_header, operation::decode);
        struct header {
            [[=hoshino::at{0}]] point center;
            [[=hoshino::at{12}]] float radius_squared;
            [[=hoshino::at{16}]] unsigned count;
        };
        auto [center, radius_squared, count] = norma::cursor(data).record<header>()??;
        if (!count || count > 65535 || data.size() != 32 + sizeof(face) * count)
            return fail(error_code::invalid_extent, operation::decode, 16);
        CollisionGeometry result{center, radius_squared};
        if (!finite(result.center) || !std::isfinite(result.radius_squared) || result.radius_squared <= 0)
            return fail(error_code::invalid_record, operation::decode);
        result.faces.resize(count);
        std::memcpy(result.faces.data(), data.data() + 32, count * sizeof(face));
        // Some exported ground meshes have collapsed triangles. Their derived planes
        // are NaNs. Only discard a face if its duplicate vertices prove it has no area.
        std::erase_if(result.faces.owned(), [](const face &f) {
            auto &v = f.corners;
            return !finite(f.normal) && finite(v[0]) && finite(v[1]) && finite(v[2]) &&
                   v[0] == f.original[0] && v[1] == f.original[1] && v[2] == f.original[2] &&
                   (v[0] == v[1] || v[0] == v[2] || v[1] == v[2]);
        });
        if (result.faces.empty())
            return fail(error_code::invalid_record, operation::decode);
        for (auto &f : result.faces) {
            if (!all_finite(f) || f.radius_squared <= 0 ||
                (f.normal.x == 0 && f.normal.y == 0 && f.normal.z == 0))
                return fail(error_code::invalid_record, operation::decode);
            for (unsigned i = 0; i < 3; ++i)
                if (f.corners[i] != f.original[i])
                    return fail(error_code::invalid_record, operation::decode);
        }
        return result;
    }
};
struct [[=hoshino::packed{32, 4}]] vertex {
    point position, normal;
    float u, v;
};
struct batch {
    unsigned material, first, count;
};
struct StageGeometry {
    std::vector<vertex> vertices;
    std::vector<unsigned> indices;
    std::vector<batch> batches;
    // Reviewed type 28 V4-32 packets. TEX0 indices survive across packet boundaries.
    static result<StageGeometry> parse(bytes d) {
        if (d.size() < 64 || d.size() > 32u * 1024 * 1024)
            return fail(error_code::invalid_header, operation::decode);
        auto word = [&](size i) { return hoshino::load_le<unsigned>(d, i); };
        const unsigned packets = word(0), start = word(12);
        if (!packets || start > d.size() || start % 16 || packets > (start / 16) || start - 16 * packets < 208 ||
            !word(16) || word(16) > (start - 16 * packets - 192) / 16)
            return fail(error_code::invalid_header, operation::decode);
        size p = start;
        StageGeometry mesh;
        for (unsigned packet = 0; packet < packets; ++packet) {
            size n = word(start - 16 * (packets - packet) + 4);
            if (n < 64 || n % 16 || n > d.size() - p || n > 4112 ||
                word(p + 12) != (0x6c008000u | unsigned((n / 16 - 2) << 16)) || word(p + 20) != n / 16 - 3 ||
                word(p + n - 16) != 0x17000000)
                return fail(error_code::invalid_extent, operation::decode, p);
            const size end = p + n - 16;
            unsigned tags = word(p + 16);
            p += 32;
            while (p < end) {
                if (!tags)
                    return fail(error_code::invalid_record, operation::decode, p);
                --tags;
                if (word(p + 8) == 14 && word(p + 4) == 0x10000000 && (word(p) & 0x7fff) == 1) {
                    if (end - p < 32 || bool(word(p) & 0x8000) != (tags == 0) || word(p + 16) >= word(16) ||
                        (word(p + 24) & 255) != 6)
                        return fail(error_code::invalid_record, operation::decode, p);
                    mesh.batches.push_back({word(200 + 16 * word(p + 16)), unsigned(mesh.indices.size()), 0});
                    p += 32;
                    continue;
                }
                unsigned count = word(p) & 0x7fff;
                if (mesh.batches.empty() || count < 3 || word(p + 4) != 0x303e4000 || word(p + 8) != 0x512 ||
                    count > (end - p - 16) / 48 || bool(word(p) & 0x8000) != (tags == 0))
                    return fail(error_code::invalid_record, operation::decode, p);
                p += 16;
                for (unsigned j = 0; j < count; ++j, p += 48) {
                    vertex v{hoshino::load_le<point>(d, p + 32), hoshino::load_le<point>(d, p + 16), hoshino::load_le<float>(d, p),
                             hoshino::load_le<float>(d, p + 4)};
                    if (!all_finite(v))
                        return fail(error_code::invalid_record, operation::decode, p);
                    unsigned index = unsigned(mesh.vertices.size());
                    mesh.vertices.push_back(v);
                    // ADC suppresses a triangle while still advancing the strip.
                    if (word(p + 8) == 0x3f808000)
                        continue;
                    if (j < 2 || word(p + 8) != 0x3f807fff)
                        return fail(error_code::invalid_record, operation::decode, p);
                    mesh.indices.push_back(index - 2 + (j & 1));
                    mesh.indices.push_back(index - 1 - (j & 1));
                    mesh.indices.push_back(index);
                    mesh.batches.back().count += 3;
                }
            }
            if (tags)
                return fail(error_code::invalid_extent, operation::decode, p);
            p += 16;
        }
        if (p != d.size() || mesh.indices.empty())
            return fail(error_code::invalid_extent, operation::decode, p);
        return mesh;
    }
};
// PS2 actor/grid element kinds from LoadGridResource (0x241a90) and LoadLevelObjects (0x2411b0).
enum class effect : unsigned {
    none, shrink, drain, reverse, slow, wobble, magnet, shield=9, steel=11, demagnetize=13, killer, turbo, spectrum=17
};
enum class render_style : unsigned char { none,block,pickup,barrier,key,lock,infuser,attractor,repulsor,enemy,portal,award,diode };
struct element_trait {
    render_style render{};
    unsigned char actor_type{}, color{};
    float grid_z{25}, obj_z{};
    unsigned short collision_rsid{};
    float broadphase_pad{};
    bool gameplay{true}, enemy{}, hazard{};
    unsigned short model_group{}, container_group{}, cue{}, bump{};
    effect power{};
};
// AddBlockActor 272e20, AddBarrierActor 272880, AddKeyActor 2721e0,
// AddLockActor 273200, AddStarActor 254710 and AddTransporterActor 270460.
// Group IDs here refer to the separately loaded actor models.
enum class element_kind : unsigned char {
    red [[=element_trait{.render=render_style::block, .actor_type=2, .obj_z=25, .collision_rsid=3015, .broadphase_pad=1000, .cue=3511, .bump=3521}]] = 1,
    green [[=element_trait{.render=render_style::block, .actor_type=2, .color=1, .obj_z=25, .collision_rsid=3015, .broadphase_pad=1000, .cue=3509, .bump=3520}]] = 2,
    blue [[=element_trait{.render=render_style::block, .actor_type=2, .color=2, .obj_z=25, .collision_rsid=3015, .broadphase_pad=1000, .cue=3508, .bump=3519}]] = 3,
    yellow [[=element_trait{.render=render_style::block, .actor_type=2, .color=3, .obj_z=25, .collision_rsid=3015, .broadphase_pad=1000, .cue=3512, .bump=3522}]] = 4,
    ice [[=element_trait{.render=render_style::block, .actor_type=2, .color=4, .obj_z=25, .collision_rsid=3015, .broadphase_pad=1000, .cue=3510, .bump=3523}]] = 5,
    hazard [[=element_trait{.render=render_style::pickup, .actor_type=5, .collision_rsid=3016, .broadphase_pad=1000, .hazard=true, .model_group=3052, .container_group=3049}]] = 6,
    slow_hazard [[=element_trait{.render=render_style::pickup, .actor_type=5, .collision_rsid=3016, .broadphase_pad=1000, .hazard=true, .model_group=3053, .container_group=3049, .cue=3536, .power=effect::slow}]] = 7,
    wobble_hazard [[=element_trait{.render=render_style::pickup, .actor_type=5, .collision_rsid=3016, .broadphase_pad=1000, .hazard=true, .model_group=3054, .container_group=3049, .cue=3537, .power=effect::wobble}]] = 8,
    drain_hazard [[=element_trait{.render=render_style::pickup, .actor_type=5, .collision_rsid=3016, .broadphase_pad=1000, .hazard=true, .model_group=3055, .container_group=3049, .cue=3538, .power=effect::drain}]] = 9,
    reverse_hazard [[=element_trait{.render=render_style::pickup, .actor_type=5, .collision_rsid=3016, .broadphase_pad=1000, .hazard=true, .model_group=3056, .container_group=3049, .cue=3539, .power=effect::reverse}]] = 10,
    shrink_hazard [[=element_trait{.render=render_style::pickup, .actor_type=5, .collision_rsid=3016, .broadphase_pad=1000, .hazard=true, .model_group=3057, .container_group=3049, .cue=3540, .power=effect::shrink}]] = 11,
    magnet_hazard [[=element_trait{.render=render_style::pickup, .actor_type=5, .collision_rsid=3016, .broadphase_pad=1000, .hazard=true, .model_group=3058, .container_group=3049, .cue=3541, .power=effect::magnet}]] = 12,
    random_hazard [[=element_trait{.render=render_style::pickup, .actor_type=5, .collision_rsid=3016, .broadphase_pad=1000, .hazard=true, .model_group=3059, .container_group=3049}]] = 13,
    barrier [[=element_trait{.render=render_style::barrier, .actor_type=4, .obj_z=25, .collision_rsid=3016, .broadphase_pad=1000, .cue=3501}]] = 14,
    key [[=element_trait{.render=render_style::key, .actor_type=6, .color=3, .collision_rsid=3016, .broadphase_pad=1000}]] = 15,
    lock [[=element_trait{.render=render_style::lock, .actor_type=7, .color=3, .collision_rsid=3016, .broadphase_pad=1000}]] = 16,
    red_star [[=element_trait{.render=render_style::infuser, .actor_type=16, .collision_rsid=3016, .broadphase_pad=-600, .cue=3506}]] = 17,
    green_star [[=element_trait{.render=render_style::infuser, .actor_type=16, .color=1, .collision_rsid=3016, .broadphase_pad=-600, .cue=3505}]] = 18,
    blue_star [[=element_trait{.render=render_style::infuser, .actor_type=16, .color=2, .collision_rsid=3016, .broadphase_pad=-600, .cue=3504}]] = 19,
    yellow_star [[=element_trait{.render=render_style::infuser, .actor_type=16, .color=3, .collision_rsid=3016, .broadphase_pad=-600, .cue=3507}]] = 20,
    attractor [[=element_trait{.render=render_style::attractor, .model_group=3069, .container_group=3073}]] = 21,
    repulsor [[=element_trait{.render=render_style::repulsor, .model_group=3071, .container_group=3073}]] = 22,
    enemy [[=element_trait{.render=render_style::enemy, .enemy=true, .model_group=3074}]] = 23,
    enemy_alt [[=element_trait{.render=render_style::enemy, .enemy=true, .model_group=3074}]] = 24,
    transporter [[=element_trait{.render=render_style::portal, .actor_type=32, .color=4, .grid_z=30, .obj_z=5}]] = 25,
    gravity_ball [[=element_trait{.render=render_style::none, .grid_z=0, .gameplay=false}]] = 26,
    satellite [[=element_trait{.render=render_style::none, .grid_z=0, .gameplay=false}]] = 27,
    moon_rock [[=element_trait{.render=render_style::none, .grid_z=0, .gameplay=false}]] = 28,
    moon [[=element_trait{.render=render_style::none, .grid_z=0, .gameplay=false}]] = 29,
    moon_ring [[=element_trait{.render=render_style::none, .grid_z=0, .gameplay=false}]] = 30,
    award_n [[=element_trait{.render=render_style::award, .actor_type=33, .color=4, .collision_rsid=3016, .broadphase_pad=1000, .model_group=3044, .cue=3510}]] = 31,
    award_e [[=element_trait{.render=render_style::award, .actor_type=34, .color=4, .collision_rsid=3016, .broadphase_pad=1000, .model_group=3045, .cue=3510}]] = 32,
    award_s [[=element_trait{.render=render_style::award, .actor_type=35, .color=4, .collision_rsid=3016, .broadphase_pad=1000, .model_group=3046, .cue=3510}]] = 33,
    award_w [[=element_trait{.render=render_style::award, .actor_type=36, .color=4, .collision_rsid=3016, .broadphase_pad=1000, .model_group=3047, .cue=3510}]] = 34,
    award_alt [[=element_trait{.render=render_style::award, .actor_type=37, .color=4, .collision_rsid=3016, .broadphase_pad=1000, .model_group=0, .cue=3510}]] = 35,
    smart_enemy [[=element_trait{.render=render_style::enemy, .enemy=true, .model_group=3074}]] = 36,
    shield_power [[=element_trait{.render=render_style::pickup, .actor_type=5, .collision_rsid=3016, .broadphase_pad=1000, .model_group=3060, .cue=3534, .power=effect::shield}]] = 37,
    spectrum_power [[=element_trait{.render=render_style::pickup, .actor_type=5, .collision_rsid=3016, .broadphase_pad=1000, .model_group=3061, .cue=3531, .power=effect::spectrum}]] = 38,
    magnet_power [[=element_trait{.render=render_style::pickup, .actor_type=5, .collision_rsid=3016, .broadphase_pad=1000, .model_group=3062, .cue=3532, .power=effect::demagnetize}]] = 39,
    killer_power [[=element_trait{.render=render_style::pickup, .actor_type=5, .collision_rsid=3016, .broadphase_pad=1000, .model_group=3063, .cue=3533, .power=effect::killer}]] = 40,
    speed_power [[=element_trait{.render=render_style::pickup, .actor_type=5, .collision_rsid=3016, .broadphase_pad=1000, .model_group=3064, .cue=3527, .power=effect::turbo}]] = 41,
    diode_n [[=element_trait{.render=render_style::diode, .actor_type=3, .collision_rsid=3015, .broadphase_pad=1000, .model_group=3040}]] = 42,
    diode_e [[=element_trait{.render=render_style::diode, .actor_type=44, .collision_rsid=3015, .broadphase_pad=1000, .model_group=3041}]] = 43,
    diode_s [[=element_trait{.render=render_style::diode, .actor_type=45, .collision_rsid=3015, .broadphase_pad=1000, .model_group=3042}]] = 44,
    diode_w [[=element_trait{.render=render_style::diode, .actor_type=46, .collision_rsid=3015, .broadphase_pad=1000, .model_group=3043}]] = 45,
    steel_power [[=element_trait{.render=render_style::pickup, .actor_type=5, .collision_rsid=3016, .broadphase_pad=1000, .model_group=3065, .cue=3533, .power=effect::steel}]] = 46,
};
inline constexpr auto element_traits = [] consteval {
    using namespace std::meta;
    std::array<element_trait, 47> result{};
    result[0] = {.grid_z=0, .gameplay=false};
    unsigned expected = 1;
    for (auto item : enumerators_of(^^element_kind)) {
        unsigned index = unsigned(extract<element_kind>(item));
        auto tags = annotations_of_with_type(item, ^^element_trait);
        if (index != expected++ || index >= result.size() || tags.size() != 1)
            throw "expected one descriptor per consecutive element ID";
        result[index] = extract<element_trait>(tags[0]);
    }
    if (expected != result.size()) throw "missing element ID";
    return result;
}();
constexpr const element_trait &traits_of(unsigned id) noexcept {
    return element_traits[id < element_traits.size() ? id : 0];
}
constexpr const element_trait &traits_of(element_kind k) noexcept { return traits_of(unsigned(k)); }
constexpr bool enemy_kind(unsigned id) noexcept { return traits_of(id).enemy; }
consteval bool verify_element_traits() {
    template for (constexpr auto e : std::meta::enumerators_of(^^element_kind)) {
        constexpr auto t = traits_of([:e:]);
        if constexpr (match ([:e:], case element_kind::red ... element_kind::ice)) {
            if (t.actor_type != 2 || t.grid_z != 25.f || t.obj_z != 25.f)
                return false;
        }
    }
    return traits_of(element_kind::red_star).broadphase_pad == -600.f &&
           traits_of(element_kind::key).grid_z == 25.f && traits_of(element_kind::key).obj_z == 0.f &&
           traits_of(element_kind::transporter).grid_z == 30.f &&
           !traits_of(element_kind::moon_rock).gameplay;
}
static_assert(verify_element_traits());

constexpr bool gameplay_kind(unsigned kind) noexcept {
    return traits_of(kind).gameplay;
}
constexpr unsigned moon_rock = unsigned(element_kind::moon_rock);
// Aggregate preserves brace-initialization of {point, kind}.
struct element {
    point center{};
    unsigned kind{};
    float rotation{};
    // The EE grid turns clockwise. Cache the inverse pair at load time for collision.
    float cosine{std::cos(rotation * std::numbers::pi_v<float> / 180.f)};
    float sine{std::sin(rotation * std::numbers::pi_v<float> / 180.f)};
    point local(point p) const noexcept {
        return {-cosine * p.x + sine * p.y, -sine * p.x - cosine * p.y, p.z};
    }
    point global(point p) const noexcept {
        return {-cosine * p.x - sine * p.y, sine * p.x - cosine * p.y, p.z};
    }
    unsigned enemy_index{};
    constexpr element_kind kind_enum() const noexcept { return element_kind(kind); }
    bool operator==(const element &) const = default;
};
struct rock_spawn {
    point center{}, euler{};
    bool operator==(const rock_spawn &) const = default;
};
// LoadGridResource transposes the three direction vectors into the EE
// light matrix and unpacks three BGR colors followed by ambient.
struct [[=hoshino::packed{84, 4}]] lighting {
    std::array<point, 3> direction{};
    std::array<point, 4> color{};
    static result<lighting> parse(bytes header) {
        if (header.size() < 92)
            return fail(error_code::invalid_extent, operation::decode);
        struct raw {
            [[=hoshino::at{40}]] std::array<point, 3> direction;
            [[=hoshino::at{76}]] std::array<std::array<std::uint8_t, 4>, 4> bgr;
        };
        auto [direction, bgr] = norma::cursor(header).record<raw>()??;
        if (!all_finite(direction))
            return fail(error_code::invalid_record, operation::decode, 40);
        lighting out{direction};
        for (unsigned i = 0; i < 4; ++i)
            out.color[i] = {float(bgr[i][2]), float(bgr[i][1]), float(bgr[i][0])};
        return out;
    }
};
static_assert(sizeof(lighting) == 84);
// AddPlatformActor consumes the first 108 bytes of each 216-byte grid record.
struct platform_path {
    [[=hoshino::at{0}]] unsigned model{};
    [[=hoshino::at{4}]] std::array<point,4> nodes{};
    [[=hoshino::at{52}]] float rate{};
    [[=hoshino::at{56}]] std::array<float,4> cruise{};
    [[=hoshino::at{72}]] std::array<float,4> slow{};
    [[=hoshino::at{88}]] std::array<float,4> range{};
    [[=hoshino::at{104}]] unsigned count{};
    static result<platform_path> read(bytes raw) {
        if (raw.size()!=216)
            return fail(error_code::invalid_extent, operation::decode);
        return norma::cursor(raw).record<platform_path>();
    }
    static result<platform_path> parse(bytes raw) {
        auto p = read(raw)??;
        if (!p.model || p.model>3 || p.count<2 || p.count>4 || !std::isfinite(p.rate) || p.rate<0)
            return fail(error_code::invalid_record,operation::decode,104);
        for (unsigned i=0;i<4;++i) {
            if (i>=p.count) p.nodes[i]={}, p.cruise[i]=p.slow[i]=p.range[i]=0;
            else if (!finite(p.nodes[i]) || !all_finite(std::array{p.cruise[i],p.slow[i],p.range[i]}))
                return fail(error_code::invalid_record,operation::decode,i);
        }
        return p;
    }
};
// LoadGridResource's 300-byte grid header (lighting at 40..92 is parsed by `lighting`).
struct grid_header {
    [[=hoshino::at{0}]] float attraction;
    [[=hoshino::at{4}]] float repulsion;
    [[=hoshino::at{8}]] float enemy_speed;
    [[=hoshino::at{12}]] float zoom;
    [[=hoshino::at{16}]] float pitch;
    [[=hoshino::at{24}]] float yaw;
    [[=hoshino::at{28}]] point initial;
    [[=hoshino::at{0x8c}]] unsigned health;       // gMaxHealthReduction / 1000
    [[=hoshino::at{0x94}]] unsigned ice_addition; // gIceAddition
    [[=hoshino::at{156}]] unsigned death_cost;
    [[=hoshino::at{228}]] float flyby_zoom;
    [[=hoshino::at{232}]] float flyby_pitch;
    [[=hoshino::at{240}]] float flyby_yaw;
    [[=hoshino::at{244}]] point flyby;
    [[=hoshino::at{256}]] point environment_rate; // envHeadingIncrement, per layer (2424e4)
    [[=hoshino::at{0x11c}]] unsigned target;      // gStageTargetTime
    [[=hoshino::at{292}]] float guard_speed;
    [[=hoshino::at{296}]] float guard_range;
};
// Header fields stored in a different form than StageLayout keeps them.
struct grid_extras {
    [[=hoshino::at{192}]] std::array<point,2> golf_tees;      // the second and third tees
    [[=hoshino::at{268}]] std::array<unsigned,4> award_order; // gStageInfuserAwardOrder (24251c)
};
struct StageLayout {
    lighting lights{};
    table<platform_path> platforms;
    float attraction{}, repulsion{}, enemy_speed{}, guard_speed{}, guard_range{};
    unsigned death_cost{}, enemy_count{};
    std::array<point,3> tees{};
    point initial;
    float yaw;
    table<element> elements;
    // Original slot order controls enemy RNG and the order of field forces.
    static constexpr unsigned element_limit=256;
    table<std::uint8_t> actors;
    // AddTransporterActor links the two actors regardless of their grid/object source.
    std::inplace_vector<unsigned, 2> portals;
    bool link_actors() {
        if(elements.size()>element_limit) return false;
        actors.clear();
        portals.clear();
        for (unsigned i = 0; i < elements.size(); ++i) {
            auto &t=traits_of(elements[i].kind);
            if(t.enemy || t.render==render_style::attractor || t.render==render_style::repulsor)
                actors.push_back(std::uint8_t(i));
            if (elements[i].kind_enum() == element_kind::transporter) {
                if (!portals.try_push_back(i))
                    return false;
            }
        }
        return portals.size() != 1;
    }
    // LoadLevelObjects kind 28 instances (AddActor 0 with MoveMoonRockActor).
    table<rock_spawn> rocks;
    point flyby{}, environment_rate{};
    float flyby_pitch{}, flyby_yaw{}, flyby_zoom{}, pitch{116}, zoom{605};
    // LoadGridResource 241b00 stores health and target time in seconds, ice recovery in milliseconds.
    unsigned health{}, ice_addition{}, target{};
    // LoadGridResource 24251c reads gStageInfuserAwardOrder from grid offsets 268..284.
    std::array<unsigned char, 4> infuser_award_order{0, 2, 3, 1};
    // LoadLevel disables planar reflections on World 1 stages 4, 6 and 10 (1-4, 1-6, 1-10).
    bool reflections_enabled{true};
    static result<StageLayout> parse(const Grid &grid, const Objects *objects = nullptr, bool golf = false) {
        if (grid.header.size() != 300 || (!golf && grid.layers.empty()) || grid.tail.size() % 216)
            return fail(error_code::invalid_header, operation::decode);
        StageLayout layout;
        if (grid.tail.size() > 3 * 216)
            return fail(error_code::invalid_extent, operation::decode,96);
        // Golf's stationary cup uses platform 1, with a single node. It is
        // tested as a scoring surface, never advanced as a moving platform.
        if (golf) {
            auto cup = platform_path::read(grid.tail)??;
            if (cup.model!=1 || cup.count!=1 || cup.rate!=0)
                return fail(error_code::invalid_record,operation::decode,96);
        }
        for (size i=0;!golf && i<grid.tail.size();i+=216)
            layout.platforms.push_back(platform_path::parse(grid.tail.subspan(i,216))??);
        auto h = norma::cursor(grid.header).record<grid_header>()??;
        auto x = norma::cursor(grid.header).record<grid_extras>()??;
        if (!all_finite(h) || h.death_cost > 3600 || std::ranges::max(x.award_order) >= 4 ||
            (golf && !all_finite(x.golf_tees)))
            return fail(error_code::invalid_record, operation::decode);
        hoshino::reflection::assign_members(layout, h);
        std::ranges::copy(x.award_order, layout.infuser_award_order.begin());
        layout.lights = lighting::parse(grid.header)??;
        if (golf)
            layout.tees = {layout.initial,x.golf_tees[0],x.golf_tees[1]};
        else
            layout.initial.z += 250.f; // AddBallActor, mode zero at 0x24e764.
        // LoadGridResource 241a90: 36-byte header, stride kinds, then stride signed heights relative to Z.
        // Cells are 50 units apart and rotate by 90 minus the angle at +20.
        for (auto &l : grid.layers) {
            if (!l.width || !l.height || l.width > 256 || l.height > 256 || l.header.size() != 36 ||
                l.stride != ((l.width * l.height + 3) & ~3u) || l.cells.size() != 5 * l.stride)
                return fail(error_code::invalid_extent, operation::decode);
            struct layer_header {
                [[=hoshino::at{0}]] point origin;
                [[=hoshino::at{20}]] float rotation;
            };
            auto [origin, rotation] = norma::cursor(l.header).record<layer_header>()??;
            if (!finite(origin) || !std::isfinite(rotation))
                return fail(error_code::invalid_record, operation::decode);
            // 2428d0 uses the integer-indexed EE tables, including their accumulated rounding.
            auto turn = std::fmod(90.f - rotation, 360.f);
            auto dir = marble_effect::circle[unsigned(turn < 0 ? turn + 360.f : turn) % 360];
            float c = dir.x, s = dir.y;
            for (unsigned y = 0; y < l.height; ++y)
                for (unsigned x = 0; x < l.width; ++x) {
                    auto kind = l.cell(0, x, y)??;
                    if (!kind)
                        continue;
                    if (!gameplay_kind(kind))
                        return fail(error_code::invalid_record, operation::decode, x, y, kind);
                    float px = origin.x + 50.f * x - 25.f * l.width, py = origin.y + 50.f * y - 25.f * l.height;
                    if (rotation != 0) {
                        float dx = px - origin.x, dy = py - origin.y;
                        px = origin.x + dx * s + dy * c;
                        py = origin.y + dy * s - dx * c;
                    }
                    size cell = size(y) * l.width + x;
                    float dz = traits_of(element_kind(kind)).grid_z;
                    float z = origin.z + float(hoshino::load_le<std::int32_t>(l.cells, l.stride + 4 * cell)) + dz;
                    layout.elements.push_back({{px, py, z}, kind, rotation});
                }
        }
        // LoadLevelObjects 2411b0 passes raw coordinates to Add* constructors: only blocks and barriers
        // add +25 inside their actor constructors, while stars/keys/locks already store final Z.
        if (objects)
            for (auto &set : objects->sets)
                for (unsigned i = 0; i < set.instances.size() / 36; ++i) {
                    auto tr = set.transform(i)??;
                    point at{tr[0], tr[1], tr[2]};
                    point rot{tr[3], tr[4], tr[5]};
                    if (!finite(at) || !finite(rot))
                        return fail(error_code::invalid_record, operation::decode);
                    if (set.kind == moon_rock)
                        layout.rocks.push_back({at, rot});
                    else if (gameplay_kind(set.kind) && !enemy_kind(set.kind)) {
                        at.z += traits_of(element_kind(set.kind)).obj_z;
                        layout.elements.push_back({at, set.kind, rot.z});
                    }
                }
        for (auto &elem : layout.elements)
            if (enemy_kind(elem.kind)) {
                if (layout.enemy_count >= 32)
                    return fail(error_code::capacity_exceeded,operation::decode,layout.enemy_count);
                elem.enemy_index = layout.enemy_count++;
            }
        return layout;
    }
    static result<StageLayout> decode(const StageAssets &s) {
        auto layout = parse(s.grid, s.objects ? &*s.objects : nullptr, s.world == worlds[11])??;
        if (!layout.link_actors()) {
            if (layout.elements.size()>element_limit)
                return s.world==worlds[0] ? fail(error_code::capacity_exceeded,operation::decode,s.group)
                                          : fail(error_code::invalid_record,operation::decode,s.group-s.world-1);
            return fail(error_code::invalid_record, operation::decode, s.group);
        }
        return layout;
    }
};
struct StageDefinition {
    unsigned group;
    StageLayout layout;
    StageGeometry walls, ground;
    CollisionGeometry wall_contacts, ground_contacts;
    // The disc parser rejects empty contact sets. Empty slots therefore
    // represent absent terrain without constructing/destroying owners on bind.
    struct terrain {
        StageGeometry mesh;
        CollisionGeometry contacts;
        explicit operator bool() const noexcept { return !contacts.faces.empty(); }
    };
    std::array<terrain,4> extra{};
    help_text help{};
    static result<StageDefinition> decode(const StageAssets &s) {
        auto row = std::ranges::find(worlds, s.world);
        if (row == std::end(worlds) || s.environment != s.world + 1 || s.group < s.world + 2 ||
            stage_id(unsigned(row - worlds), s.group - s.world - 1) != s.group)
            return fail(error_code::invalid_argument, operation::decode);
        auto child = [&](unsigned index) -> result<bytes> {
            return s.arena.read({s.group,index},index <= 2 || (index>=8 && index<=10) ? 28 : 44);
        };
        auto layout = StageLayout::decode(s)??;
        // LoadLevel disables planar reflections on World 1 stages 4, 6 and 10 (groups 105, 107, 111).
        layout.reflections_enabled = (s.world == 100 || s.world == 114 || s.world == 128) &&
                                     s.group != s.world + 5 && s.group != s.world + 7 && s.group != s.world + 11;
        StageDefinition result{s.group,
                               std::move(layout),
                               StageGeometry::parse(child(0)??)??,
                               StageGeometry::parse(child(1)??)??,
                               CollisionGeometry::parse(child(3)??)??,
                               CollisionGeometry::parse(child(4)??)??};
        for (unsigned i=0;i<=3;++i) {
            unsigned model = i ? 7+i : 2;
            if (s.arena.find({s.group,model}))
                result.extra[i] = terrain{StageGeometry::parse(child(model)??)??,CollisionGeometry::parse(child(model+3)??)??};
        }
        if (s.world == worlds[11] && !result.extra[1])
            return fail(error_code::invalid_record, operation::decode, s.group);
        for (auto &path : result.layout.platforms)
            if (!result.extra[path.model])
                return fail(error_code::invalid_record,operation::decode,s.group);
        return result;
    }
};
}
