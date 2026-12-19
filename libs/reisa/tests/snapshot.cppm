export module reisa_tests.snapshot;
import std;
import madi;
import madi.bench;
import reisa;

namespace reisa_tests::snapshot_detail {
struct Position {
    float x, y, z;
};
struct Velocity {
    float x, y, z;
};
struct [[=reisa::sparse_set{}]] Health {
    std::int32_t hp;
};
struct [[=reisa::rare{}]] Boss {
    std::uint32_t phase;
};
struct [[=reisa::resource{}]] Rng {
    std::uint64_t state;
};
struct Stunned {};
struct [[=reisa::relation{}]] child_of {};
struct [[=reisa::event{256}]] Hit {
    std::uint32_t target;
    float amount;
};

using World = reisa::world<reisa::schema<Position, Velocity, Health, Boss, Rng, Stunned, child_of, Hit>>;

inline World open_world() { return std::move(*World::open({.capacity = 1u << 16, .max_tables = 32})); }

inline std::uint64_t next(Rng &r) {
    r.state ^= r.state << 13, r.state ^= r.state >> 7, r.state ^= r.state << 17;
    return r.state;
}

inline void step(World &w, std::vector<reisa::entity> &live) {
    Rng &rng = w.resource<Rng>();
    for (int k = 0; k < 8; ++k) {
        const std::uint64_t r = next(rng);
        const auto op = r % 7;
        if (op < 2 || live.empty()) {
            auto e = *w.spawn(Position{static_cast<float>(r % 97), 0, 0}, Velocity{1, 0.5f, 0});
            if (r & 8)
                (void)w.insert(e, Health{static_cast<std::int32_t>(r % 50)});
            if (r & 16)
                (void)w.insert(e, Boss{static_cast<std::uint32_t>(r % 3)});
            if (!live.empty() && (r & 32))
                (void)w.attach<child_of>(e, live[(r >> 8) % live.size()]);
            live.push_back(e);
        } else {
            const std::size_t i = (r >> 4) % live.size();
            const reisa::entity e = live[i];
            if (op == 2) {
                (void)w.destroy(e);
                live[i] = live.back();
                live.pop_back();
            } else if (op == 3) {
                if (w.has<Stunned>(e))
                    (void)w.remove<Stunned>(e);
                else
                    (void)w.insert(e, Stunned{});
            } else if (op == 4) {
                (void)w.events<Hit>().push(Hit{e.index(), 1.5f});
            } else {
                (void)w.remove<Health>(e);
            }
        }
    }
    w.query<reisa::write<Position>, reisa::read<Velocity>>().each_chunk([](auto p, auto v, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i)
            p.x[i] += v.x[i] * 0.25f, p.y[i] += v.y[i];
    });
    w.query<reisa::write<Health>>().each([](Health &h) { h.hp -= 1; });
    w.advance();
}

inline std::vector<std::byte> random_bytes(std::size_t n, std::uint64_t seed) {
    std::vector<std::byte> b(n);
    for (auto &x : b) {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        x = static_cast<std::byte>(seed >> 56);
    }
    return b;
}
}

export namespace reisa_tests::snapshot {
using namespace reisa_tests::snapshot_detail;

[[=madi::Suite{"snapshot", "10k ticks: equal worlds, equal hashes"}]] void ten_thousand_ticks() {
    auto a = open_world(), b = open_world();
    a.resource<Rng>().state = b.resource<Rng>().state = 0x9E3779B97F4A7C15ULL;
    std::vector<reisa::entity> la, lb;
    bool equal = true;
    for (int t = 0; t < 10000; ++t) {
        step(a, la);
        step(b, lb);
        if (t % 97 == 0)
            equal &= reisa::world_hash(a, t) == reisa::world_hash(b, t);
    }
    equal &= reisa::world_hash(a, 1) == reisa::world_hash(b, 1);
    madi::EXPECT!(equal);
    madi::EXPECT!(a.size() > 100u);
    const auto before = reisa::world_hash(a, 1);
    (void)a.patch<Position>(la[la.size() / 2], [](Position &p) { p.z = std::bit_cast<float>(std::bit_cast<std::uint32_t>(p.z) ^ 1u); });
    madi::EXPECT!(reisa::world_hash(a, 1) != before);
}

[[=madi::Suite{"snapshot", "hash = lane_hash of stream"}]] void stream_definition() {
    auto w = open_world();
    w.resource<Rng>().state = 12345;
    std::vector<reisa::entity> live;
    for (int t = 0; t < 300; ++t)
        step(w, live);
    std::vector<std::byte> stream(reisa::hashed_size(w));
    madi::REQUIRE_MATCH!(reisa::write_hashed_stream(w, stream), {.value: auto n});
    madi::EXPECT!(reisa::lane_hash(stream, 5) == reisa::world_hash(w, 5));
    madi::EXPECT!(reisa::state_hash128(stream, 5) == reisa::world_hash(w, 5));
}

[[=madi::Suite{"snapshot", "rollback: restore + resimulate"}]] void rollback() {
    // Run 400 ticks saving each; rewind 8 ticks, resimulate them, and land on the same hash. Then
    // rewind past structural changes (tables created after the save) and compare again.
    auto w = open_world();
    w.resource<Rng>().state = 777;
    auto ring = std::move(*reisa::rollback_ring::open({.slots = 32, .bytes_per_slot = 1u << 22}));
    std::vector<reisa::entity> live;
    std::vector<std::vector<reisa::entity>> lives(32);
    for (std::uint64_t t = 0; t < 400; ++t) {
        madi::REQUIRE_MATCH!(ring.save(w, t), {.value});
        lives[t % 32] = live;
        step(w, live);
    }
    const auto final_hash = reisa::world_hash(w, 3);
    const std::uint64_t back = 392;
    madi::REQUIRE_MATCH!(ring.restore(w, back), {.value});
    live = lives[back % 32];
    for (std::uint64_t t = back; t < 400; ++t)
        step(w, live);
    madi::EXPECT!(reisa::world_hash(w, 3) == final_hash);
    madi::EXPECT!(!ring.has(300));
    madi::REQUIRE_MATCH!(ring.restore(w, 300), {.error: reisa::error::invalid_argument});
}

[[=madi::Suite{"snapshot", "restore into a fresh world"}]] void fresh_world() {
    auto a = open_world();
    a.resource<Rng>().state = 4242;
    std::vector<reisa::entity> la;
    for (int t = 0; t < 500; ++t)
        step(a, la);
    std::vector<std::byte> bytes(reisa::state_size(a));
    madi::REQUIRE_MATCH!(reisa::save_state(a, bytes), {.value: auto n});
    auto b = open_world();
    madi::REQUIRE_MATCH!(reisa::restore_state(b, bytes), {.value});
    madi::EXPECT!(reisa::world_hash(b, 8) == reisa::world_hash(a, 8));
    // Both continue identically (b's handles are a's: same pool state).
    auto lb = la;
    for (int t = 0; t < 200; ++t) {
        step(a, la);
        step(b, lb);
    }
    madi::EXPECT!(reisa::world_hash(b, 8) == reisa::world_hash(a, 8));
    madi::EXPECT!(b.size() == a.size());
}

[[=madi::Suite{"snapshot", "malformed snapshots and deltas"}]] void malformed() {
    auto w = open_world();
    w.resource<Rng>().state = 1;
    std::vector<reisa::entity> live;
    for (int t = 0; t < 50; ++t)
        step(w, live);
    std::vector<std::byte> bytes(reisa::state_size(w));
    (void)reisa::save_state(w, bytes);
    auto other = open_world();
    madi::REQUIRE_MATCH!(reisa::restore_state(other, std::span{bytes}.first(bytes.size() - 1)), {.error: reisa::error::malformed_delta});
    madi::REQUIRE_MATCH!(reisa::restore_state(other, std::span{bytes}.first(8)), {.error: reisa::error::malformed_delta});
    const auto base = random_bytes(1000, 1), target = random_bytes(1200, 2);
    std::vector<std::byte> delta(reisa::max_delta_bytes(base.size(), target.size()));
    auto n = reisa::encode_delta(base, target, delta);
    madi::REQUIRE!(n.has_value());
    delta.resize(*n);
    std::vector<std::byte> image(2048);
    std::copy(base.begin(), base.end(), image.begin());
    madi::REQUIRE_MATCH!(reisa::apply_delta(image, 999, delta), {.error: reisa::error::malformed_delta});
    madi::REQUIRE_MATCH!(reisa::apply_delta(std::span{image}.first(1100), 1000, delta), {.error: reisa::error::malformed_delta});
    madi::REQUIRE_MATCH!(reisa::apply_delta(image, 1000, std::span{delta}.first(delta.size() - 1)), {.error: reisa::error::malformed_delta});
    auto bad = delta;
    const std::uint32_t far = 1000;
    std::memcpy(bad.data() + 16, &far, 4);
    madi::REQUIRE_MATCH!(reisa::apply_delta(image, 1000, bad), {.error: reisa::error::malformed_delta});
    madi::REQUIRE_MATCH!(reisa::apply_delta(image, 1000, delta), {.value: 1200uz});
    madi::EXPECT!(std::equal(target.begin(), target.end(), image.begin()));
    std::vector<std::byte> back(reisa::max_delta_bytes(target.size(), base.size()));
    auto m = reisa::encode_delta(target, base, back);
    back.resize(*m);
    madi::REQUIRE_MATCH!(reisa::apply_delta(image, 1200, back), {.value: 1000uz});
    madi::EXPECT!(std::equal(base.begin(), base.end(), image.begin()));
}

[[=madi::Suite{"snapshot", "delta of world images"}]] void world_delta() {
    auto w = open_world();
    w.resource<Rng>().state = 99;
    std::vector<reisa::entity> live;
    for (int t = 0; t < 200; ++t)
        step(w, live);
    std::vector<std::byte> a(reisa::state_size(w) + 4096), b(a.size() * 2);
    const std::size_t na = *reisa::save_state(w, a);
    step(w, live);
    const std::size_t nb = *reisa::save_state(w, b);
    std::vector<std::byte> delta(reisa::max_delta_bytes(na, nb));
    auto d = reisa::encode_delta(std::span{a}.first(na), std::span{b}.first(nb), delta);
    madi::REQUIRE!(d.has_value());
    madi::EXPECT!(*d < nb / 2); // one tick changes a small part of the image
    std::vector<std::byte> image(b.size());
    std::copy(a.begin(), a.begin() + na, image.begin());
    madi::REQUIRE_MATCH!(reisa::apply_delta(image, na, std::span{delta}.first(*d)), {.value: auto size});
    auto restored = open_world();
    madi::REQUIRE_MATCH!(reisa::restore_state(restored, std::span{image}.first(nb)), {.value});
    madi::EXPECT!(reisa::world_hash(restored, 0) == reisa::world_hash(w, 0));
}

[[=madi::Suite{"snapshot", "zero allocation: save, hash, restore"}]] void no_allocation() {
    auto w = open_world();
    w.resource<Rng>().state = 31337;
    std::vector<reisa::entity> live;
    live.reserve(4096);
    for (int t = 0; t < 200; ++t)
        step(w, live);
    auto ring = std::move(*reisa::rollback_ring::open({.slots = 8, .bytes_per_slot = 1u << 22}));
    (void)ring.save(w, 0);
    auto measured = madi::bench::count([&] {
        for (std::uint64_t t = 1; t < 9; ++t)
            (void)ring.save(w, t);
        madi::bench::do_not_optimize!(reisa::world_hash(w, 1).lo);
        (void)ring.restore(w, 4);
    });
    madi::REQUIRE!(measured.has_value());
    madi::EXPECT!(measured->allocations_tracked);
    madi::EXPECT!(measured->allocations == 0u);
}
[[=madi::Suite{"snapshot", "regrowth does not resurrect abandoned sparse, page or tag entries"}]]
void regrowth() {
    auto w = std::move(*World::open({.capacity = 600000, .max_tables = 8}));
    std::vector<std::byte> image(reisa::state_size(w));
    madi::REQUIRE!(reisa::save_state(w, image).has_value());
    for (int pass = 0; pass < 2; ++pass) {
        for (unsigned i = 0; i <= 530000; ++i) (void)w.spawn();
        auto old = w.at(529999), high = w.at(530000);
        if (!pass) {
            madi::REQUIRE!(w.insert(old, Boss{2}).has_value());
            madi::REQUIRE!(w.insert(old, Health{4}).has_value());
            madi::REQUIRE!(w.insert(old, Stunned{}).has_value());
            madi::REQUIRE!(reisa::restore_state(w, image).has_value());
        } else {
            madi::REQUIRE!(w.insert(high, Boss{3}).has_value());
            madi::REQUIRE!(w.insert(high, Health{7}).has_value());
            madi::REQUIRE!(w.insert(high, Stunned{}).has_value());
            madi::EXPECT!(!w.has<Boss>(old) && !w.has<Health>(old) && !w.has<Stunned>(old));
        }
    }
}

[[=madi::Suite{"snapshot", "page history and event half do not change logical hash"}]] void canonical_pages() {
    auto a = open_world(), b = open_world();
    reisa::entity first{}, last{};
    for (unsigned i = 0; i <= 128; ++i) {
        last = *a.spawn(Position{});
        (void)b.spawn(Position{});
        if (!i) first = last;
    }
    (void)a.insert(first, Boss{1});
    (void)a.insert(last, Boss{2});
    (void)b.insert(last, Boss{2});
    (void)b.insert(first, Boss{1});
    b.advance();
    madi::EXPECT!(reisa::world_hash(a, 1) == reisa::world_hash(b, 1));
}

[[=madi::Suite{"snapshot", "reject obsolete version and invalid live count, recover from valid image"}]]
void reject_pool() {
    auto w = open_world();
    (void)w.spawn(Position{});
    std::vector<std::byte> image(reisa::state_size(w));
    madi::REQUIRE!(reisa::save_state(w, image).has_value());
    for (unsigned offset : {4u, 20u}) {
        auto bad = image;
        bad[offset] = static_cast<std::byte>(offset == 4 ? 1 : 2);
        madi::EXPECT!(!reisa::restore_state(w, bad).has_value());
        madi::REQUIRE!(reisa::restore_state(w, image).has_value());
    }
}
}
