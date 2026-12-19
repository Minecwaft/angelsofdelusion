export module reisa_tests.dynamic;
import std;
import madi;
import madi.bench;
import reisa;

namespace reisa_tests::dynamic_detail {
struct Position {
    float x, y, z;
};
struct Velocity {
    float x, y, z;
};
struct Frozen {};
struct [[=reisa::sparse_set{}]] Marker {
    std::uint32_t v;
};
using World = reisa::world<reisa::schema<Position, Velocity, Frozen, Marker>>;
template<class W> concept can_remove = requires(W &w, reisa::entity e, reisa::component_id id) {
    w.dynamic().remove(e,id);
};
static_assert(can_remove<World> && !can_remove<const World>);

inline World open_world(std::uint32_t max_dynamic = 8) {
    return std::move(*World::open({.capacity = 1u << 14, .max_tables = 64, .max_dynamic = max_dynamic}));
}

struct Health {
    float hp;
    std::int32_t armor;
    std::uint64_t owner;
};
inline constexpr reisa::field_desc health_fields[]{
    {"hp", reisa::field_kind::f32, 0}, {"armor", reisa::field_kind::i32, 4}, {"owner", reisa::field_kind::u64, 8}};
inline reisa::component_desc health_desc(reisa::layout l, std::string_view name = "mod.health") {
    return {.name = name, .size = sizeof(Health), .align = alignof(Health), .fields = health_fields, .kind = l};
}
template <class T> inline std::span<const std::byte> bytes_of(const T &v) { return std::as_bytes(std::span{&v, 1}); }
}

export namespace reisa_tests::dynamic {
using namespace reisa_tests::dynamic_detail;

[[=madi::Suite{"dynamic","last configured mask bit and runtime id are usable"}]]
void mask_limit() {
    reisa::component_mask mask{};
    for(unsigned id:{255u,256u,511u}) if(id<reisa::max_components) {
        mask.set(id);
        madi::EXPECT!(mask.test(id));
    }
    auto w=std::move(*World::open({.capacity=64,.max_tables=8,.max_dynamic=reisa::max_components-4}));
    auto d=w.dynamic();
    auto e=*w.spawn(Position{});
    std::array<std::byte,4> data{};
    for(unsigned i=4;i<reisa::max_components;++i) {
        auto name=std::to_string(i);
        auto id=d.define({.name=name,.size=4,.align=4});
        madi::REQUIRE!(id && id->value==i);
        if(i==255 || i==256 || i==511) madi::REQUIRE!(d.insert(e,*id,data).has_value());
    }
    madi::EXPECT!(!d.define({.name="excess",.size=4,.align=4}));
}

[[=madi::Suite{"dynamic", "restoring exchanged component widths rebuilds table offsets"}]]
void restore_offsets() {
    auto setup = [](World &w, unsigned bytes) {
        auto d = w.dynamic();
        auto x = *d.define({.name = "x", .size = bytes, .align = 4});
        auto y = *d.define({.name = "y", .size = 12u - bytes, .align = 4});
        std::array<std::byte, 8> data{};
        for (unsigned i = 0; i < 48; ++i) {
            auto e = *w.spawn(Position{});
            data.fill(static_cast<std::byte>(i));
            (void)d.insert(e, x, std::span{data}.first(bytes));
            data.fill(static_cast<std::byte>(i + 48));
            (void)d.insert(e, y, std::span{data}.first(12u - bytes));
        }
        return y;
    };
    auto a = open_world(), b = open_world();
    auto y = setup(a, 8);
    setup(b, 4);
    std::vector<std::byte> image(reisa::state_size(a));
    madi::REQUIRE!(reisa::save_state(a, image).has_value());
    madi::REQUIRE!(reisa::restore_state(b, image).has_value());
    std::array<std::byte, 4> value{};
    madi::REQUIRE!(b.dynamic().read(b.at(17), y, value).has_value());
    madi::EXPECT!(value.front() == std::byte{65});
}

[[=madi::Suite{"dynamic", "restore rejects a runtime layout that define would reject"}]]
void restore_rejects_padding() {
    // Grow the saved layout's size past its last field: trailing padding define() refuses, so
    // restore must refuse it too rather than hash uninitialized bytes.
    auto a = open_world();
    madi::REQUIRE!(a.dynamic().define(health_desc(reisa::layout::aos)).has_value());
    std::vector<std::byte> image(reisa::state_size(a));
    madi::REQUIRE!(reisa::save_state(a, image).has_value());
    auto intact = open_world();
    madi::REQUIRE!(reisa::restore_state(intact, image).has_value());
    constexpr std::string_view name{"mod.health\0", 11};
    const auto at = std::ranges::search(image, std::as_bytes(std::span{name})).begin();
    madi::REQUIRE!(at != image.end());
    const auto size_at = static_cast<std::size_t>(at - image.begin()) + 32;
    std::uint32_t size{};
    std::memcpy(&size, image.data() + size_at, 4);
    madi::REQUIRE!(size == sizeof(Health));
    size += alignof(Health);
    std::memcpy(image.data() + size_at, &size, 4);
    auto padded = open_world();
    madi::EXPECT!(!reisa::restore_state(padded, image));
}

[[=madi::Suite{"dynamic", "define: ids follow statics"}]] void define_ids() {
    auto w = open_world();
    auto d = w.dynamic();
    const auto hp_r = d.define(health_desc(reisa::layout::aos));
    madi::REQUIRE!(hp_r.has_value());
    const auto hp = *hp_r;
    madi::EXPECT!(hp.value == World::component_count);
    madi::EXPECT!(d.runtime(hp) && d.defined(hp) && d.count() == 1u);
    madi::EXPECT!(d.find("mod.health") == std::optional{hp});
    madi::EXPECT!(d.find("reisa_tests::dynamic_detail::Velocity") == std::optional{World::id<Velocity>});
    madi::EXPECT!(d.name(World::id<Position>) == "reisa_tests::dynamic_detail::Position");
    madi::EXPECT!(d.name(hp) == "mod.health" && d.field_name(hp, 1) == "armor");
    madi::EXPECT!(d.kind_of(hp, 2) == reisa::field_kind::u64);
    madi::EXPECT!(d.info(hp).size == 16u && d.info(hp).fields[2].prefix == 8u);
    const auto blob_r = d.define({.name = "blob", .size = 24, .align = 8});
    madi::REQUIRE!(blob_r.has_value());
    const auto blob = *blob_r;
    madi::EXPECT!(d.info(blob).field_count == 1u && d.info(blob).fields[0].size == 24u);
}

[[=madi::Suite{"dynamic", "bad descriptors rejected"}]] void define_rejects() {
    auto w = open_world(2);
    auto d = w.dynamic();
    using reisa::error;
    const reisa::field_desc overlap[]{{"a", reisa::field_kind::u32, 0}, {"b", reisa::field_kind::u32, 2}};
    const reisa::field_desc past[]{{"a", reisa::field_kind::u64, 8}};
    const reisa::field_desc misaligned[]{{"a", reisa::field_kind::u32, 2}};
    madi::REQUIRE_MATCH!(d.define({.name = "", .size = 4, .align = 4}), {.error: error::invalid_argument});
    madi::REQUIRE_MATCH!(d.define({.name = "reisa_tests::dynamic_detail::Position", .size = 4, .align = 4}), {.error: error::invalid_argument});
    madi::REQUIRE_MATCH!(d.define({.name = "x", .size = 6, .align = 4}), {.error: error::invalid_argument});
    madi::REQUIRE_MATCH!(d.define({.name = "x", .size = 4, .align = 3}), {.error: error::invalid_argument});
    madi::REQUIRE_MATCH!(d.define({.name = "x", .size = 8, .align = 4, .fields = overlap}), {.error: error::invalid_argument});
    madi::REQUIRE_MATCH!(d.define({.name = "x", .size = 8, .align = 8, .fields = past}), {.error: error::invalid_argument});
    madi::REQUIRE_MATCH!(d.define({.name = "x", .size = 8, .align = 4, .fields = misaligned}), {.error: error::invalid_argument});
    // Gaps and trailing padding would carry the caller's uninitialized bytes into world_hash.
    const reisa::field_desc gap[]{{"a", reisa::field_kind::u32, 0}, {"b", reisa::field_kind::u32, 8}};
    const reisa::field_desc tail[]{{"a", reisa::field_kind::u32, 0}};
    madi::REQUIRE_MATCH!(d.define({.name = "x", .size = 12, .align = 4, .fields = gap}), {.error: error::invalid_argument});
    madi::REQUIRE_MATCH!(d.define({.name = "x", .size = 8, .align = 4, .fields = tail}), {.error: error::invalid_argument});
    madi::REQUIRE_MATCH!(d.define({.name = "x", .size = 0, .storage = reisa::backend_kind::sparse_set}), {.error: error::invalid_argument});
    madi::REQUIRE_MATCH!(d.define({.name = "x", .size = 4, .align = 4, .kind = reisa::layout::soa, .storage = reisa::backend_kind::sparse_set}),
                         {.error: error::invalid_argument});
    madi::REQUIRE_MATCH!(d.define({.name = "x", .size = 4, .align = 4, .storage = reisa::backend_kind::sparse_set, .track_changes = true}),
                         {.error: error::invalid_argument});
    madi::REQUIRE_MATCH!(d.define({.name = "x", .size = 4, .align = 4, .storage = reisa::backend_kind::paged}), {.error: error::invalid_argument});
    madi::REQUIRE_MATCH!(d.define({.name = "a_name_that_is_far_too_long_for_the_registry", .size = 4, .align = 4}),
                         {.error: error::invalid_argument});
    madi::EXPECT!(d.count() == 0u);
    madi::REQUIRE_MATCH!(d.define({.name = "one", .size = 4, .align = 4}), {.value: auto});
    madi::REQUIRE_MATCH!(d.define({.name = "one", .size = 4, .align = 4}), {.error: error::invalid_argument});
    madi::REQUIRE_MATCH!(d.define({.name = "tag", .size = 0}), {.value: auto});
    madi::REQUIRE_MATCH!(d.define({.name = "three", .size = 4, .align = 4}), {.error: error::capacity_exhausted});
    madi::REQUIRE_MATCH!(World::open({.capacity = 64, .max_tables = 4, .max_dynamic = reisa::max_components - 3}), {.error: error::invalid_argument});
}

[[=madi::Suite{"dynamic", "insert/read/write/remove"}]] void entity_ops() {
    using reisa::error;
    for (reisa::layout l : {reisa::layout::aos, reisa::layout::soa}) {
        auto w = open_world();
        auto d = w.dynamic();
        const auto hp = *d.define(health_desc(l));
        std::vector<reisa::entity> es;
        for (std::uint32_t i = 0; i < 300; ++i)
            es.push_back(*w.spawn(Position{static_cast<float>(i), 0, 0}));
        for (std::uint32_t i = 0; i < 300; i += 2)
            madi::REQUIRE_MATCH!(d.insert(es[i], hp, bytes_of(Health{float(i), int(i) * 3, i * 7ull})), {.value});
        madi::REQUIRE_MATCH!(d.insert(es[0], hp), {.error: error::already_present});
        madi::REQUIRE_MATCH!(d.insert(es[1], hp, std::span<const std::byte>{}.first(0)), {.value}); // zeroed
        madi::REQUIRE_MATCH!(d.insert(es[3], World::id<Position>), {.error: error::invalid_argument});
        bool ok = true;
        for (std::uint32_t i = 0; i < 300; i += 2) {
            Health h{};
            ok &= d.read(es[i], hp, std::as_writable_bytes(std::span{&h, 1})).has_value();
            ok &= h.hp == float(i) && h.armor == int(i) * 3 && h.owner == i * 7ull;
            ok &= w.get<Position>(es[i])->x == float(i); // the static column moved with the row
            ok &= *d.field<std::int32_t>(es[i], hp, 1) == int(i) * 3;
        }
        madi::EXPECT!(ok);
        Health z{1, 1, 1};
        (void)d.read(es[1], hp, std::as_writable_bytes(std::span{&z, 1}));
        madi::EXPECT!(z.hp == 0.0f && z.armor == 0 && z.owner == 0u);
        madi::REQUIRE_MATCH!(d.write(es[2], hp, bytes_of(Health{-1, -2, 3})), {.value});
        madi::EXPECT!(*d.field<float>(es[2], hp, 0) == -1.0f);
        madi::EXPECT!(d.field<float>(es[5], hp, 0) == nullptr);
        madi::REQUIRE_MATCH!(d.remove(es[2], hp), {.value});
        madi::REQUIRE_MATCH!(d.remove(es[2], hp), {.error: error::component_missing});
        madi::EXPECT!(!d.has(es[2], hp) && d.has(es[4], hp) && d.has(es[4], World::id<Position>));
        madi::EXPECT!(w.get<Position>(es[2])->x == 2.0f);
        (void)w.destroy(es[4]);
        madi::REQUIRE_MATCH!(d.read(es[4], hp, std::as_writable_bytes(std::span{&z, 1})), {.error: error::entity_dead});
    }
}

struct Body {
    float x, y;
    [[=reisa::cold{}]] std::uint32_t label;
};
struct BodyHot {
    float x, y;
};
[[=madi::Suite{"dynamic", "a split static component through a runtime query: hot rows and cold columns"}]] void split_access() {
    using Split = reisa::world<reisa::schema<Body>>;
    static_assert(Split::info_of<Body>.kind == reisa::layout::split);
    auto w = std::move(*Split::open({.capacity = 1024, .max_tables = 4, .max_dynamic = 1}));
    for (std::uint32_t i = 0; i < 700; ++i)
        (void)w.spawn(Body{float(i), 1.0f, i});
    auto q = w.dynamic().query({.write = {Split::id<Body>}});
    madi::REQUIRE!(q.has_value());
    q->each_chunk([](const reisa::dynamic_chunk &c) {
        auto hot = c.hot_rows<BodyHot>(0);
        auto label = c.column<const std::uint32_t>(0, 2);
        for (std::size_t i = 0; i < hot.size(); ++i)
            hot[i].y = float(label[i]) * 2.0f;
    });
    bool same = true;
    w.query<reisa::read<Body>>().each([&](const Body &b) { same &= b.y == float(b.label) * 2.0f && b.x == float(b.label); });
    madi::EXPECT!(same);
}

[[=madi::Suite{"dynamic", "runtime query = static query"}]] void query_matches_static() {
    // The same update through a static query and through a runtime query over runtime twins of
    // the components gives bit-identical results, in both layouts.
    for (reisa::layout l : {reisa::layout::aos, reisa::layout::soa}) {
        auto w = open_world();
        auto d = w.dynamic();
        const reisa::field_desc xyz[]{{"x", reisa::field_kind::f32, 0}, {"y", reisa::field_kind::f32, 4}, {"z", reisa::field_kind::f32, 8}};
        const auto rp = *d.define({.name = "rt.position", .size = 12, .align = 4, .fields = xyz, .kind = l});
        const auto rv = *d.define({.name = "rt.velocity", .size = 12, .align = 4, .fields = xyz, .kind = l});
        const auto frozen = *d.define({.name = "rt.frozen", .size = 0});
        std::vector<reisa::entity> es;
        for (std::uint32_t i = 0; i < 5000; ++i) {
            const Position p{float(i % 97), float(i % 13), 1.0f};
            const Velocity v{0.5f + float(i % 7), -1.0f, 0.25f};
            auto e = *w.spawn(p, v);
            (void)d.insert(e, rp, bytes_of(p));
            (void)d.insert(e, rv, bytes_of(v));
            if (i % 3 == 0)
                (void)w.insert(e, Frozen{}), (void)d.insert(e, frozen);
            es.push_back(e);
        }
        w.query<reisa::write<Position>, reisa::read<Velocity>, reisa::without<Frozen>>().each([](Position &p, const Velocity &v) {
            p.x += v.x * 0.5f, p.y += v.y * 0.5f, p.z += v.z * 0.5f;
        });
        auto q = d.query({.write = {rp}, .read = {rv}, .without = {frozen}});
        madi::REQUIRE!(q.has_value());
        madi::EXPECT!(q->size() == 5000u - 1667u && q->term(rv) == 1u);
        std::uint32_t seen = 0;
        q->each_chunk([&](const reisa::dynamic_chunk &c) {
            seen += static_cast<std::uint32_t>(c.size());
            if (c.info(0).kind == reisa::layout::soa) {
                for (std::uint32_t f = 0; f < 3; ++f) {
                    auto p = c.column<float>(0, f);
                    auto v = c.column<const float>(1, f);
                    for (std::size_t i = 0; i < p.size(); ++i)
                        p[i] += v[i] * 0.5f;
                }
            } else {
                auto p = c.rows<Position>(0);
                auto v = c.rows<const Velocity>(1);
                for (std::size_t i = 0; i < p.size(); ++i)
                    p[i].x += v[i].x * 0.5f, p[i].y += v[i].y * 0.5f, p[i].z += v[i].z * 0.5f;
            }
        });
        madi::EXPECT!(seen == 5000u - 1667u);
        bool same = true;
        for (auto e : es) {
            Position p{};
            (void)d.read(e, rp, std::as_writable_bytes(std::span{&p, 1}));
            const Position s = *w.get<Position>(e);
            same &= std::bit_cast<std::array<std::uint32_t, 3>>(p) == std::bit_cast<std::array<std::uint32_t, 3>>(s);
        }
        madi::EXPECT!(same);
    }
}

[[=madi::Suite{"dynamic", "query: rejects bad terms"}]] void query_rejects() {
    using reisa::error;
    auto w = open_world();
    auto d = w.dynamic();
    const auto hp = *d.define(health_desc(reisa::layout::aos));
    const auto tag = *d.define({.name = "rt.tag", .size = 0});
    madi::REQUIRE_MATCH!(d.query({.write = {hp}, .read = {hp}}), {.error: error::invalid_argument});
    madi::REQUIRE_MATCH!(d.query({.read = {tag}}), {.error: error::invalid_argument});
    madi::REQUIRE_MATCH!(d.query({.read = {World::id<Marker>}}), {.error: error::invalid_argument});
    madi::REQUIRE_MATCH!(d.query({.read = {hp}, .without = {World::id<Frozen>}}), {.error: error::invalid_argument});
    madi::REQUIRE_MATCH!(d.query({.read = {reisa::component_id{200}}}), {.error: error::invalid_argument});
    madi::REQUIRE!(d.query({.read = {hp}, .with = {tag}}).has_value());
}

[[=madi::Suite{"dynamic", "static query with_id"}]] void static_with_id() {
    auto w = open_world();
    auto d = w.dynamic();
    const auto tag = *d.define({.name = "rt.enemy", .size = 0});
    std::uint32_t tagged = 0;
    for (std::uint32_t i = 0; i < 1000; ++i) {
        auto e = *w.spawn(Position{1, 0, 0});
        if (i % 4 == 0)
            (void)d.insert(e, tag), ++tagged;
    }
    auto base = w.query<reisa::read<Position>>();
    auto with = base.with_id(tag);
    auto without = base.without_id(tag);
    madi::REQUIRE!(with.has_value() && without.has_value());
    madi::EXPECT!(with->count() == tagged && without->count() == 1000u - tagged);
    madi::REQUIRE_MATCH!(base.with_id(reisa::component_id{100}), {.error: reisa::error::invalid_argument});
    madi::REQUIRE_MATCH!(base.with_id(World::id<Marker>), {.error: reisa::error::invalid_argument});
}

[[=madi::Suite{"dynamic", "snapshot: restore defines"}]] void snapshot_round_trip() {
    auto a = open_world();
    auto d = a.dynamic();
    const auto hp = *d.define(health_desc(reisa::layout::soa));
    std::vector<reisa::entity> es;
    for (std::uint32_t i = 0; i < 2000; ++i) {
        auto e = *a.spawn(Position{float(i), 0, 0});
        if (i % 3 != 0)
            (void)d.insert(e, hp, bytes_of(Health{float(i), 1, i}));
        es.push_back(e);
    }
    std::vector<std::byte> image(reisa::state_size(a));
    madi::REQUIRE!(reisa::save_state(a, image).has_value());
    auto b = open_world();
    madi::REQUIRE_MATCH!(reisa::restore_state(b, image), {.value});
    madi::EXPECT!(reisa::world_hash(b, 2) == reisa::world_hash(a, 2));
    madi::EXPECT!(b.dynamic().find("mod.health") == std::optional{hp});
    Health h{};
    madi::REQUIRE_MATCH!(b.dynamic().read(es[5], hp, std::as_writable_bytes(std::span{&h, 1})), {.value});
    madi::EXPECT!(h.hp == 5.0f && h.owner == 5u);
    // Defining a different layout under the same id changes the hash.
    auto c = open_world();
    (void)c.dynamic().define(health_desc(reisa::layout::aos));
    auto e = open_world();
    (void)e.dynamic().define(health_desc(reisa::layout::soa));
    madi::EXPECT!(reisa::world_hash(c, 2) != reisa::world_hash(e, 2));
}

[[=madi::Suite{"dynamic", "zero allocation after define"}]] void no_allocation() {
    auto w = open_world();
    auto d = w.dynamic();
    std::vector<reisa::entity> es;
    es.reserve(4096);
    for (std::uint32_t i = 0; i < 4096; ++i)
        es.push_back(*w.spawn(Position{1, 2, 3}));
    float sum = 0;
    auto measured = madi::bench::count([&] {
        const auto hp = *d.define(health_desc(reisa::layout::soa));
        for (auto e : es)
            (void)d.insert(e, hp, bytes_of(Health{2, 3, 4}));
        auto q = d.query({.write = {hp}, .read = {World::id<Position>}});
        if (q)
            q->each_chunk([&](const reisa::dynamic_chunk &c) {
                for (float v : c.column<float>(0))
                    sum += v;
            });
        for (auto e : es)
            (void)d.remove(e, hp);
    });
    madi::REQUIRE!(measured.has_value());
    madi::EXPECT!(measured->allocations_tracked);
    madi::EXPECT!(measured->allocations == 0u);
    madi::EXPECT!(sum == 2.0f * 4096);
}
[[=madi::Suite{"dynamic", "runtime sparse_set: entity ops, destroy, snapshots"}]] void sparse_runtime() {
    using reisa::error;
    auto w = open_world();
    auto d = w.dynamic();
    auto hp = *d.define({.name = "mod.sparse_health", .size = sizeof(Health), .align = alignof(Health), .fields = health_fields,
                         .storage = reisa::backend_kind::sparse_set});
    madi::EXPECT!(d.sparse(hp));
    std::vector<reisa::entity> es;
    for (std::uint32_t i = 0; i < 100; ++i)
        es.push_back(*w.spawn(Position{static_cast<float>(i), 0, 0}));
    for (std::uint32_t i = 0; i < 100; i += 2)
        madi::REQUIRE!(d.insert(es[i], hp, bytes_of(Health{static_cast<float>(i), 1, i})).has_value());
    const auto table_before = w.tables().mask(w.stats().tables - 1); // inserting moved no row
    madi::EXPECT!(w.stats().tables == 2u);                            // the empty table and Position's
    (void)table_before;
    madi::REQUIRE_MATCH!(d.insert(es[0], hp), {.error: error::already_present});
    madi::EXPECT!(d.has(es[2], hp) && !d.has(es[3], hp));
    Health h{};
    madi::REQUIRE!(d.read(es[4], hp, std::as_writable_bytes(std::span{&h, 1})).has_value());
    madi::EXPECT!(h.hp == 4.0f && h.owner == 4u);
    *d.field<float>(es[4], hp, 0) = 40.0f;
    madi::REQUIRE!(d.write(es[6], hp, bytes_of(Health{60.0f, 2, 6})).has_value());
    madi::REQUIRE!(d.remove(es[8], hp).has_value());
    madi::REQUIRE_MATCH!(d.remove(es[8], hp), {.error: error::component_missing});
    madi::REQUIRE!(w.destroy(es[10]).has_value()); // destroy erases runtime sparse values too
    std::uint32_t holders = 0;
    float sum = 0;
    d.each_sparse(hp, [&](reisa::entity, std::span<std::byte> v) {
        Health x;
        std::memcpy(&x, v.data(), sizeof x);
        ++holders;
        sum += x.hp;
    });
    madi::EXPECT!(holders == 48u);
    madi::REQUIRE_MATCH!(d.query({.read = {hp}}), {.error: error::invalid_argument});
    auto ring = std::move(*reisa::rollback_ring::open({.slots = 2, .bytes_per_slot = 1u << 20}));
    madi::REQUIRE!(ring.save(w, 0).has_value());
    const auto before = reisa::world_hash(w, 1);
    madi::REQUIRE!(d.write(es[12], hp, bytes_of(Health{-1.0f, 0, 0})).has_value());
    madi::REQUIRE!(d.remove(es[14], hp).has_value());
    madi::EXPECT!(reisa::world_hash(w, 1) != before);
    madi::REQUIRE!(ring.restore(w, 0).has_value());
    madi::EXPECT!(reisa::world_hash(w, 1) == before);
    madi::REQUIRE!(d.read(es[12], hp, std::as_writable_bytes(std::span{&h, 1})).has_value());
    madi::EXPECT!(h.hp == 12.0f && d.has(es[14], hp) && d.has(es[4], hp) && *d.field<float>(es[4], hp, 0) == 40.0f);
}

[[=madi::Suite{"dynamic", "aosoa runtime columns, per 16-row block"}]] void aosoa_runtime() {
    auto w = open_world();
    auto d = w.dynamic();
    auto hp = *d.define(health_desc(reisa::layout::aosoa, "mod.block_health"));
    std::vector<reisa::entity> es;
    for (std::uint32_t i = 0; i < 1000; ++i) {
        es.push_back(*w.spawn(Position{}));
        madi::REQUIRE!(d.insert(es.back(), hp, bytes_of(Health{static_cast<float>(i), static_cast<std::int32_t>(i), i})).has_value());
    }
    for (std::uint32_t i = 0; i < 1000; i += 7) // row moves through aosoa regions
        madi::REQUIRE!(w.insert(es[i], Velocity{1, 0, 0}).has_value());
    auto q = *d.query({.write = {hp}});
    std::uint32_t rows = 0, calls = 0;
    bool ok = true;
    q.each_chunk([&](const reisa::dynamic_chunk &c) {
        ++calls;
        ok &= c.size() <= 16u && c.first() % 16u == 0u;
        auto hpv = c.column<float>(0, 0);
        auto owner = c.column<std::uint64_t>(0, 2);
        for (std::size_t r = 0; r < c.size(); ++r) {
            ok &= static_cast<std::uint64_t>(hpv[r]) == owner[r];
            hpv[r] += 0.5f;
        }
        rows += static_cast<std::uint32_t>(c.size());
    });
    madi::EXPECT!(ok && rows == 1000u && calls >= 1000u / 16u);
    Health h{};
    madi::REQUIRE!(d.read(es[700], hp, std::as_writable_bytes(std::span{&h, 1})).has_value());
    madi::EXPECT!(h.hp == 700.5f && h.armor == 700 && h.owner == 700u);
}

[[=madi::Suite{"dynamic", "changed/added filters on tracked runtime components"}]] void runtime_changes() {
    auto w = open_world();
    auto d = w.dynamic();
    auto hp = *d.define({.name = "mod.tracked", .size = 4, .align = 4, .track_changes = true});
    std::vector<reisa::entity> es;
    for (std::uint32_t i = 0; i < 2000; ++i) {
        es.push_back(*w.spawn(Position{}));
        madi::REQUIRE!(d.insert(es.back(), hp).has_value());
    }
    auto changed = *d.query({.read = {hp}, .changed = {hp}});
    auto count = [&](reisa::dynamic_query<World> &q) {
        std::uint32_t n = 0;
        q.each_chunk([&](const reisa::dynamic_chunk &c) { n += static_cast<std::uint32_t>(c.size()); });
        return n;
    };
    madi::EXPECT!(count(changed) == 2000u); // everything is new
    madi::EXPECT!(count(changed) == 0u);    // nothing since
    const std::uint32_t v = 7;
    madi::REQUIRE!(d.write(es[5], hp, bytes_of(v)).has_value());
    const std::uint32_t seen = count(changed);
    madi::EXPECT!(seen >= 1u && seen < 2000u); // the written chunk only
    madi::EXPECT!(count(changed) == 0u);
    auto writer = *d.query({.write = {hp}});
    writer.each_chunk([](const reisa::dynamic_chunk &) {});
    madi::EXPECT!(count(changed) == 2000u);
    // added: only the chunks a new holder entered.
    auto added = *d.query({.added = {hp}});
    (void)count(added);
    auto late = *w.spawn(Position{});
    madi::REQUIRE!(d.insert(late, hp).has_value());
    const std::uint32_t fresh = count(added);
    madi::EXPECT!(fresh >= 1u && fresh < 2001u);
    auto plain = *d.define({.name = "mod.plain", .size = 4, .align = 4});
    madi::REQUIRE_MATCH!(d.query({.changed = {plain}}), {.error: reisa::error::invalid_argument});
}

[[=madi::Suite{"dynamic", "command buffers record runtime ids"}]] void runtime_commands() {
    auto w = open_world();
    auto d = w.dynamic();
    auto table_hp = *d.define(health_desc(reisa::layout::soa, "mod.cmd_table"));
    auto sparse_hp = *d.define({.name = "mod.cmd_sparse", .size = 4, .align = 4, .storage = reisa::backend_kind::sparse_set});
    auto cmds = std::move(*reisa::command_set<World>::open({.workers = 1}));
    std::vector<reisa::entity> es;
    for (std::uint32_t i = 0; i < 10; ++i)
        es.push_back(*w.spawn(Position{}));
    auto &buf = cmds.buffer(0);
    buf.begin(0, 0);
    const std::uint32_t five = 5;
    for (std::uint32_t i = 0; i < 10; ++i) {
        madi::REQUIRE!(buf.insert_id(es[i], table_hp, bytes_of(Health{static_cast<float>(i), 0, i})).has_value());
        madi::REQUIRE!(buf.insert_id(es[i], sparse_hp).has_value());
    }
    madi::REQUIRE!(buf.set_id(es[3], sparse_hp, bytes_of(five)).has_value());
    madi::REQUIRE!(buf.remove_id(es[4], table_hp).has_value());
    madi::REQUIRE!(buf.insert_id(es[5], sparse_hp).has_value()); // applied after the first: fails
    madi::REQUIRE!(buf.set_id(es[6], table_hp, bytes_of(five)).has_value()); // wrong size: fails
    auto stats = cmds.apply(w);
    madi::REQUIRE!(stats.has_value());
    madi::EXPECT!(stats->applied == 22u && stats->failed == 2u);
    std::uint32_t got = 0;
    madi::REQUIRE!(d.read(es[3], sparse_hp, std::as_writable_bytes(std::span{&got, 1})).has_value());
    madi::EXPECT!(got == 5u && !d.has(es[4], table_hp) && d.has(es[9], table_hp));
}
}
