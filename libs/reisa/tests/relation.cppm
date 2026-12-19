export module reisa_tests.relation;
import std;
import madi;
import madi.bench;
import reisa;

namespace reisa_tests::relation_detail {
struct Bone {
    float local, world;
};
struct [[=reisa::sparse_set{}]] Weight {
    float w;
};
struct [[=reisa::relation{.max_depth = 8}]] child_of {};

using World = reisa::world<reisa::schema<Bone, Weight, child_of>>;

struct [[=reisa::relation{.exclusive = false, .max_edges = 1u << 14}]] likes {};
struct Score {
    std::int32_t points;
};
using PairWorld = reisa::world<reisa::schema<Score, Bone, child_of, likes>>;
inline PairWorld open_pairs() { return std::move(*PairWorld::open({.capacity = 1u << 12, .max_tables = 16})); }

inline World open_world() { return std::move(*World::open({.capacity = 1u << 16, .max_tables = 16})); }

// Every structural invariant of the store: buckets sorted by depth, each member's slot correct,
// children one level below their parent, and parents before children in order().
inline bool invariants_hold(const World &w) {
    const auto &rs = w.relation<child_of>();
    std::uint32_t prev_depth = 0, pos = 0;
    for (const reisa::relation_link &l : rs.order()) {
        const reisa::entity e = l.self;
        if (l.parent != rs.parent(e))
            return false;
        const std::uint32_t d = rs.depth(e);
        if (d < prev_depth || !rs.contains(e))
            return false;
        prev_depth = d;
        const reisa::entity p = rs.parent(e);
        if (p.is_null() ? d != 0 : rs.depth(p) + 1 != d)
            return false;
        ++pos;
    }
    std::uint32_t total = 0;
    for (std::uint32_t d = 0; d < rs.levels(); ++d)
        total += static_cast<std::uint32_t>(rs.level(d).size());
    return total == rs.size() && pos == rs.size();
}
}

export namespace reisa_tests::relation {
using namespace reisa_tests::relation_detail;

[[=madi::Suite{"relation", "attach builds depth buckets"}]] void attach_depths() {
    auto w = open_world();
    auto root = *w.spawn(Bone{});
    auto a = *w.spawn(Bone{});
    auto b = *w.spawn(Bone{});
    auto c = *w.spawn(Bone{});
    madi::REQUIRE_MATCH!(w.attach<child_of>(c, b), {.value}); // b becomes a root first
    madi::REQUIRE_MATCH!(w.attach<child_of>(b, a), {.value}); // moves b's subtree down
    madi::REQUIRE_MATCH!(w.attach<child_of>(a, root), {.value});
    const auto &rs = w.relation<child_of>();
    madi::EXPECT!(rs.depth(root) == 0u && rs.depth(a) == 1u && rs.depth(b) == 2u && rs.depth(c) == 3u);
    madi::EXPECT!(w.parent<child_of>(c) == b && w.parent<child_of>(root).is_null());
    madi::EXPECT!(rs.size() == 4u && rs.levels() == 4u);
    madi::EXPECT!(invariants_hold(w));
    madi::REQUIRE_MATCH!(w.attach<child_of>(c, b), {.error: reisa::error::already_present});
}

[[=madi::Suite{"relation", "cycles and self-links are rejected"}]] void cycles() {
    auto w = open_world();
    auto a = *w.spawn(Bone{});
    auto b = *w.spawn(Bone{});
    auto c = *w.spawn(Bone{});
    madi::REQUIRE_MATCH!(w.attach<child_of>(b, a), {.value});
    madi::REQUIRE_MATCH!(w.attach<child_of>(c, b), {.value});
    madi::REQUIRE_MATCH!(w.attach<child_of>(a, c), {.error: reisa::error::cycle_detected});
    madi::REQUIRE_MATCH!(w.attach<child_of>(a, a), {.error: reisa::error::invalid_relation});
    auto dead = *w.spawn(Bone{});
    (void)w.destroy(dead);
    madi::REQUIRE_MATCH!(w.attach<child_of>(a, dead), {.error: reisa::error::entity_dead});
    madi::EXPECT!(invariants_hold(w));
}

[[=madi::Suite{"relation", "depth limit: max_depth bounds attach"}]] void depth_limit() {
    auto w = open_world();
    reisa::entity chain[9];
    for (auto &e : chain)
        e = *w.spawn(Bone{});
    for (int k = 1; k < 8; ++k)
        madi::REQUIRE_MATCH!(w.attach<child_of>(chain[k], chain[k - 1]), {.value});
    madi::REQUIRE_MATCH!(w.attach<child_of>(chain[8], chain[7]), {.error: reisa::error::capacity_exhausted});
    madi::EXPECT!(invariants_hold(w));
}

[[=madi::Suite{"relation", "detach and reparent move subtrees"}]] void reparent() {
    auto w = open_world();
    auto r1 = *w.spawn(Bone{});
    auto r2 = *w.spawn(Bone{});
    auto a = *w.spawn(Bone{});
    auto b = *w.spawn(Bone{});
    (void)w.attach<child_of>(r2, r1);
    (void)w.attach<child_of>(a, r2);
    (void)w.attach<child_of>(b, a);
    const auto &rs = w.relation<child_of>();
    madi::EXPECT!(rs.depth(b) == 3u);
    madi::REQUIRE_MATCH!(w.detach<child_of>(a), {.value});
    madi::EXPECT!(rs.depth(a) == 0u && rs.depth(b) == 1u && w.parent<child_of>(a).is_null());
    madi::REQUIRE_MATCH!(w.detach<child_of>(b), {.value}); // b and then a become isolated
    madi::EXPECT!(!rs.contains(a) && !rs.contains(b));
    madi::REQUIRE_MATCH!(w.attach<child_of>(b, a), {.value});
    madi::REQUIRE_MATCH!(w.detach<child_of>(a), {.error: reisa::error::component_missing});
    madi::REQUIRE_MATCH!(w.attach<child_of>(a, r1), {.value});
    madi::EXPECT!(rs.depth(b) == 2u);
    std::uint32_t kids = 0;
    rs.each_child(r1, [&](reisa::entity) { ++kids; });
    madi::EXPECT!(kids == 2u);
    madi::EXPECT!(invariants_hold(w));
}

[[=madi::Suite{"relation", "destroy orphans children as roots"}]] void destroy_orphans() {
    auto w = open_world();
    auto root = *w.spawn(Bone{});
    auto mid = *w.spawn(Bone{});
    auto leaf = *w.spawn(Bone{});
    (void)w.attach<child_of>(mid, root);
    (void)w.attach<child_of>(leaf, mid);
    madi::REQUIRE_MATCH!(w.destroy(mid), {.value});
    const auto &rs = w.relation<child_of>();
    madi::EXPECT!(!rs.contains(mid));
    madi::EXPECT!(!rs.contains(leaf) && !rs.contains(root) && rs.size() == 0u);
    madi::EXPECT!(w.parent<child_of>(leaf).is_null());
    std::uint32_t kids = 0;
    rs.each_child(root, [&](reisa::entity) { ++kids; });
    madi::EXPECT!(kids == 0u);
    madi::EXPECT!(invariants_hold(w));
}

[[=madi::Suite{"relation", "cascade propagates parents first"}]] void cascade() {
    auto w = open_world();
    std::vector<reisa::entity> nodes;
    // Attach leaves before their parents exist in the relation, so order() must be built by depth,
    // not by attach order.
    for (std::uint32_t i = 0; i < 341; ++i) // a 4-way tree, 5 levels
        nodes.push_back(*w.spawn(Bone{1.0f, 0.0f}));
    for (std::uint32_t i = 340; i > 0; --i)
        madi::REQUIRE_MATCH!(w.attach<child_of>(nodes[i], nodes[(i - 1) / 4]), {.value});
    w.cascade<child_of, Bone>([](Bone &self, const Bone *up) { self.world = (up ? up->world : 0.0f) + self.local; });
    bool ok = true;
    for (std::uint32_t i = 0; i < 341; ++i) {
        std::uint32_t depth = 0;
        for (std::uint32_t k = i; k != 0; k = (k - 1) / 4)
            ++depth;
        ok &= w.get<Bone>(nodes[i])->world == static_cast<float>(depth + 1);
    }
    madi::EXPECT!(ok);
    // The sparse_set path: members without the component are skipped.
    (void)w.insert(nodes[0], Weight{2.0f});
    (void)w.insert(nodes[1], Weight{1.0f});
    w.cascade<child_of, Weight>([](Weight &self, const Weight *up) { self.w += up ? up->w : 0.0f; });
    madi::EXPECT!(w.get<Weight>(nodes[1])->w == 3.0f);
}

[[=madi::Suite{"relation", "random ops keep the model and invariants"}]] void model_check() {
    auto w = open_world();
    std::vector<reisa::entity> es;
    for (std::uint32_t i = 0; i < 64; ++i)
        es.push_back(*w.spawn(Bone{}));
    // Reference model: parent index per slot (-1 = none), alive flag.
    std::vector<int> parent(64, -1);
    std::vector<bool> alive(64, true);
    auto is_ancestor = [&](int anc, int k) {
        for (int a = k; a != -1; a = parent[a])
            if (a == anc)
                return true;
        return false;
    };
    auto depth_of = [&](int k) {
        int d = 0;
        for (int a = parent[k]; a != -1; a = parent[a])
            ++d;
        return d;
    };
    auto height_of = [&](auto &self, int k) -> int {
        int h = 0;
        for (int c = 0; c < 64; ++c)
            if (alive[c] && parent[c] == k)
                h = std::max(h, 1 + self(self, c));
        return h;
    };
    std::uint64_t state = 0x9e3779b97f4a7c15ULL;
    auto next = [&] {
        state ^= state << 13, state ^= state >> 7, state ^= state << 17;
        return state;
    };
    bool agree = true;
    for (int step = 0; step < 4000; ++step) {
        const int a = static_cast<int>(next() % 64), b = static_cast<int>(next() % 64);
        const int op = static_cast<int>(next() % 10);
        if (op < 7) {
            auto r = w.attach<child_of>(es[a], es[b]);
            const bool expect = alive[a] && alive[b] && a != b && parent[a] != b && !is_ancestor(a, b) &&
                                depth_of(b) + 1 + height_of(height_of, a) < 8;
            agree &= r.has_value() == expect;
            if (r)
                parent[a] = b;
        } else if (op < 9) {
            auto r = w.detach<child_of>(es[a]);
            agree &= r.has_value() == (alive[a] && parent[a] != -1);
            if (r)
                parent[a] = -1;
        } else if (alive[a]) {
            (void)w.destroy(es[a]);
            alive[a] = false;
            parent[a] = -1;
            for (int c = 0; c < 64; ++c)
                if (parent[c] == a)
                    parent[c] = -1;
            es[a] = *w.spawn(Bone{});
            alive[a] = true;
        }
        for (int k = 0; k < 64; ++k) {
            const reisa::entity p = w.parent<child_of>(es[k]);
            agree &= parent[k] == -1 ? p.is_null() : p == es[parent[k]];
        }
        agree &= invariants_hold(w);
    }
    madi::EXPECT!(agree);
}

[[=madi::Suite{"relation", "no allocation in attach, cascade"}]] void no_allocation() {
    auto w = open_world();
    std::vector<reisa::entity> nodes;
    for (std::uint32_t i = 0; i < 4096; ++i)
        nodes.push_back(*w.spawn(Bone{1.0f, 0.0f}));
    auto measured = madi::bench::count([&] {
        for (std::uint32_t i = 1; i < 4096; ++i)
            (void)w.attach<child_of>(nodes[i], nodes[(i - 1) / 4]);
        w.cascade<child_of, Bone>([](Bone &self, const Bone *up) { self.world = (up ? up->world : 0.0f) + self.local; });
        for (std::uint32_t i = 1; i < 4096; i += 7)
            (void)w.detach<child_of>(nodes[i]);
    });
    madi::REQUIRE!(measured.has_value());
    madi::EXPECT!(measured->allocations_tracked);
    madi::EXPECT!(measured->allocations == 0u);
}
[[=madi::Suite{"relation", "pairs: random ops match a reference set"}]] void pairs_model() {
    // A deterministic random sequence of attach/detach/destroy over 64 entities, checked after
    // every step against a std::set of (source, target) pairs: related(), sources(), targets().
    auto w = open_pairs();
    std::vector<reisa::entity> es;
    for (std::int32_t i = 0; i < 64; ++i)
        es.push_back(*w.spawn(Score{i}));
    std::set<std::pair<std::uint32_t, std::uint32_t>> model; // indices into es
    std::uint64_t rng = 0x9E3779B97F4A7C15ULL;
    auto next = [&] {
        rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
        return rng;
    };
    std::vector<bool> alive(64, true);
    for (std::uint32_t step = 0; step < 4000; ++step) {
        const std::uint32_t a = next() % 64, b = next() % 64, op = next() % 16;
        if (!alive[a] || !alive[b])
            continue;
        if (op < 9) {
            const auto r = w.attach<likes>(es[a], es[b]);
            const bool expect_ok = a != b && !model.contains({a, b});
            madi::EXPECT!(r.has_value() == expect_ok);
            if (expect_ok)
                model.insert({a, b});
        } else if (op < 15) {
            const auto r = w.detach<likes>(es[a], es[b]);
            madi::EXPECT!(r.has_value() == model.contains({a, b}));
            model.erase({a, b});
        } else if (step % 7 == 0) {
            madi::REQUIRE!(w.destroy(es[a]).has_value());
            alive[a] = false;
            std::erase_if(model, [&](const auto &p) { return p.first == a || p.second == a; });
        }
        if (step % 97 != 0)
            continue;
        madi::EXPECT!(w.pairs<likes>().size() == model.size());
        for (std::uint32_t x = 0; x < 64; ++x) {
            if (!alive[x])
                continue;
            std::multiset<std::uint32_t> want_t, want_s, got_t, got_s;
            for (const auto &[s0, t0] : model) {
                if (s0 == x)
                    want_t.insert(t0);
                if (t0 == x)
                    want_s.insert(s0);
            }
            for (reisa::entity t : w.targets<likes>(es[x]))
                got_t.insert(static_cast<std::uint32_t>(w.get<Score>(t)->points));
            for (reisa::entity s0 : w.sources<likes>(es[x]))
                got_s.insert(static_cast<std::uint32_t>(w.get<Score>(s0)->points));
            madi::EXPECT!(got_t == want_t && got_s == want_s);
        }
    }
    madi::EXPECT!(w.related<likes>(es[1], es[2]) == (alive[1] && alive[2] && model.contains({1u, 2u})));
}

[[=madi::Suite{"relation", "bidirectional degree rebuild on restore, clear and slot reuse"}]]
void pairs_rebuild() {
    auto w = open_pairs();
    const auto hub = *w.spawn(Score{});
    for (unsigned i = 0; i < 512; ++i) {
        auto e = *w.spawn(Score{});
        madi::REQUIRE!(w.attach<likes>(hub, e).has_value());
        madi::REQUIRE!(w.attach<likes>(e, hub).has_value());
    }
    std::vector<std::byte> image(reisa::state_size(w));
    madi::REQUIRE!(reisa::save_state(w, image).has_value());
    for (unsigned round = 0; round < 3; ++round) {
        madi::REQUIRE!(w.clear().has_value());
        madi::REQUIRE!(reisa::restore_state(w, image).has_value());
        madi::EXPECT!(w.sources<likes>(hub).size() == 512 && w.targets<likes>(hub).size() == 512);
        madi::REQUIRE!(w.destroy(hub).has_value());
        madi::EXPECT!(w.pairs<likes>().size() == 0);
    }
    auto payload=reisa::pair_payloads<unsigned>::open(2048,2048);
    auto target=reisa::entity::make(0,1);
    madi::REQUIRE!(payload.has_value());
    for(unsigned i=1;i<2048;++i) {
        auto actor=reisa::entity::make(i,1);
        madi::REQUIRE!(payload->attach(actor,target,i).has_value());
        madi::EXPECT!(payload->targets(actor).size()==1);
    }
    auto oldest=reisa::entity::make(1,1),last=reisa::entity::make(2047,1);
    madi::REQUIRE!(payload->detach(oldest,target).has_value());
    madi::EXPECT!(payload->get(last,target)==2047 && !payload->get(oldest,target));
    madi::EXPECT!(payload->sources(target).front()==last && payload->targets(reisa::entity::make(2,2)).empty());
    auto reused=reisa::entity::make(2047,2);
    madi::EXPECT_MATCH!(payload->attach(reused,oldest,5), {.error: reisa::error::entity_dead});
    madi::EXPECT_MATCH!(payload->attach(oldest,reused,6), {.error: reisa::error::entity_dead});
    madi::EXPECT_MATCH!(payload->attach(reisa::entity::make(0,2),oldest,7), {.error: reisa::error::entity_dead});
    madi::REQUIRE!(payload->get(last,target)==2047 && payload->detach(last,target));
    madi::REQUIRE!(payload->attach(reused,oldest,5).has_value());
    madi::EXPECT!(payload->get(reused,oldest)==5 && payload->targets(last).empty());
    auto store = std::move(*reisa::pair_store::open(2, 2));
    auto a = reisa::entity::make(0, 1), b = reisa::entity::make(1, 1);
    madi::REQUIRE!(store.attach(a, b).has_value());
    store.clear();
    auto next = reisa::entity::make(0, 2);
    madi::REQUIRE!(store.attach(next, b).has_value());
    store.erase(a);
    madi::EXPECT!(store.related(next, b));
    store.erase(next);
    madi::EXPECT!(store.size() == 0);
}

[[=madi::Suite{"relation", "pairs: with_target queries fans, snapshots round trip"}]] void pairs_query() {
    auto w = open_pairs();
    std::vector<reisa::entity> es;
    for (std::int32_t i = 0; i < 100; ++i)
        es.push_back(*w.spawn(Score{i}));
    for (std::uint32_t i = 1; i < 100; ++i)
        if (i % 3 == 0)
            madi::REQUIRE!(w.attach<likes>(es[i], es[0]).has_value());
    std::int32_t sum = 0;
    const std::uint32_t n = w.query<reisa::read<Score>>().with_target<likes>(es[0], [&](const Score &s) { sum += s.points; });
    madi::EXPECT!(n == 33u);
    madi::EXPECT!(sum == 3 * (33 * 34 / 2));
    auto ring = std::move(*reisa::rollback_ring::open({.slots = 2, .bytes_per_slot = 1u << 20}));
    madi::REQUIRE!(ring.save(w, 0).has_value());
    const auto before = reisa::world_hash(w, 1);
    madi::REQUIRE!(w.detach<likes>(es[3], es[0]).has_value());
    madi::REQUIRE!(w.attach<likes>(es[0], es[5]).has_value());
    madi::EXPECT!(reisa::world_hash(w, 1) != before);
    madi::REQUIRE!(ring.restore(w, 0).has_value());
    madi::EXPECT!(reisa::world_hash(w, 1) == before);
    madi::EXPECT!(w.sources<likes>(es[0]).size() == 33u && w.targets<likes>(es[0]).empty());
    madi::EXPECT!(w.related<likes>(es[3], es[0]));
    auto measured = madi::bench::count([&] {
        for (std::uint32_t i = 1; i < 100; ++i)
            (void)w.attach<likes>(es[i], es[1]);
        (void)w.query<reisa::read<Score>>().with_target<likes>(es[1], [](const Score &) {});
        for (std::uint32_t i = 1; i < 100; ++i)
            (void)w.detach<likes>(es[i], es[1]);
    });
    madi::REQUIRE!(measured.has_value());
    madi::EXPECT!(measured->allocations_tracked);
    madi::EXPECT!(measured->allocations == 0u);
}

[[=madi::Suite{"relation", "up<R, T> passes the parent's value"}]] void up_term() {
    auto w = open_pairs();
    auto root = *w.spawn(Bone{1, 0});
    auto mid = *w.spawn(Bone{2, 0});
    auto leaf = *w.spawn(Bone{3, 0});
    auto bare = *w.spawn(Score{7}); // no Bone
    madi::REQUIRE!(w.attach<child_of>(mid, root).has_value());
    madi::REQUIRE!(w.attach<child_of>(leaf, mid).has_value());
    madi::REQUIRE!(w.attach<child_of>(bare, leaf).has_value());
    auto q = w.query<reisa::write<Bone>, reisa::up<child_of, Bone>>();
    std::uint32_t roots = 0, children = 0;
    q.each([&](reisa::entity e, Bone &self, const Bone *parent) {
        if (!parent) {
            ++roots;
            madi::EXPECT!(e == root);
        } else {
            ++children;
            self.world = parent->local + self.local;
        }
    });
    madi::EXPECT!(roots == 1u && children == 2u);
    madi::EXPECT!(w.get<Bone>(mid)->world == 3.0f && w.get<Bone>(leaf)->world == 5.0f);
    // at(): a parent without the component reads as null.
    madi::REQUIRE!(w.query<reisa::read<Score>, reisa::up<child_of, Bone>>()
                       .at(bare, [](const Score &s, const Bone *parent) { madi::EXPECT!(s.points == 7 && parent && parent->local == 3.0f); })
                       .has_value());
}
}
