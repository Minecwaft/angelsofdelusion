export module reisa_tests.model;
import std;
import madi;
import reisa;

namespace reisa_tests::model_detail {
struct Base {
    std::uint32_t id;
};
struct Mark {}; // a bitset tag (inferred)
struct [[=reisa::fragmenting{}]] Group {};

struct X_aos {
    std::uint32_t a;
    float b;
};
struct [[=reisa::soa{}]] X_soa {
    std::uint32_t a;
    float b;
};
struct [[=reisa::aosoa{}]] X_aosoa {
    std::uint32_t a;
    float b;
};
struct X_split {
    std::uint32_t a;
    [[=reisa::cold{}]] float b;
};
struct [[=reisa::sparse_set{}]] X_sparse {
    std::uint32_t a;
    float b;
};
struct [[=reisa::rare{}]] X_rare {
    std::uint32_t a;
    float b;
};

struct rng {
    std::uint64_t s;
    std::uint32_t next(std::uint32_t n) noexcept {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return static_cast<std::uint32_t>(s % n);
    }
};

struct slot {
    reisa::entity e = reisa::entity::null();
    bool has_x = false, mark = false, group = false;
    std::uint32_t a = 0;
    float b = 0;
};

template <class X> std::uint32_t run_model(std::uint64_t seed, std::uint32_t ops) {
    using World = reisa::world<reisa::schema<Base, X, Mark, Group>>;
    auto w = std::move(*World::open({.capacity = 4096, .max_tables = 32}));
    std::vector<slot> model;
    rng r{seed};
    std::uint32_t bad = 0;
    auto live = [&]() -> slot * {
        if (model.empty())
            return nullptr;
        return &model[r.next(static_cast<std::uint32_t>(model.size()))];
    };
    auto check = [&] {
        std::uint32_t count = 0, marked = 0, grouped = 0;
        std::uint64_t sum = 0;
        for (const slot &m : model) {
            count += m.has_x;
            marked += m.has_x && m.mark;
            grouped += m.has_x && m.group;
            sum += m.has_x ? m.a : 0;
            const auto got = w.template get<X>(m.e);
            if (m.has_x != got.has_value() || (m.has_x && (got->a != m.a || got->b != m.b)))
                ++bad;
            if (w.template has<Mark>(m.e) != m.mark || w.template has<Group>(m.e) != m.group)
                ++bad;
        }
        std::uint32_t q = 0;
        std::uint64_t qsum = 0;
        w.template query<reisa::read<X>>().each([&](reisa::entity e, const X &x) {
            ++q;
            qsum += x.a;
            bad += !w.alive(e);
        });
        bad += q != count || qsum != sum;
        bad += w.template query<reisa::read<X>, reisa::with<Mark>>().count() != marked;
        bad += w.template query<reisa::read<X>, reisa::with<Group>>().count() != grouped;
        bad += w.size() != model.size();
    };
    for (std::uint32_t op = 0; op < ops; ++op) {
        const std::uint32_t kind = model.size() < 64 ? 0 : r.next(9);
        slot *m = live();
        switch (kind) {
        case 0: // spawn, sometimes with X
            if (model.size() < 3000) {
                slot s;
                const std::uint32_t id = op;
                if (r.next(2) == 0) {
                    s.has_x = true;
                    s.a = id;
                    s.b = static_cast<float>(id) * 0.5f;
                    s.e = *w.spawn(Base{id}, X{s.a, s.b});
                } else {
                    s.e = *w.spawn(Base{id});
                }
                model.push_back(s);
            }
            break;
        case 1: // destroy
            bad += !w.destroy(m->e).has_value();
            *m = model.back();
            model.pop_back();
            break;
        case 2: // insert X
            if (!m->has_x) {
                m->has_x = true;
                m->a = op * 3;
                m->b = static_cast<float>(op);
                bad += !w.insert(m->e, X{m->a, m->b}).has_value();
            } else {
                bad += w.insert(m->e, X{0, 0}).has_value(); // already_present
            }
            break;
        case 3: // remove X
            bad += w.template remove<X>(m->e).has_value() != m->has_x;
            m->has_x = false;
            break;
        case 4: // set X
            if (m->has_x) {
                m->a += 7;
                m->b -= 1.0f;
                bad += !w.set(m->e, X{m->a, m->b}).has_value();
            }
            break;
        case 5: // toggle the bitset tag
            if (m->mark)
                bad += !w.template remove<Mark>(m->e).has_value();
            else
                bad += !w.insert(m->e, Mark{}).has_value();
            m->mark = !m->mark;
            break;
        case 6: // toggle the fragmenting tag
            if (m->group)
                bad += !w.template remove<Group>(m->e).has_value();
            else
                bad += !w.insert(m->e, Group{}).has_value();
            m->group = !m->group;
            break;
        case 7: // write every X through a query
            w.template query<reisa::write<X>>().each([](X &x) { x.a += 1; });
            for (slot &s : model)
                s.a += s.has_x;
            break;
        default: // destroy + respawn: reuses the freed slot with a new generation
        {
            const reisa::entity old = m->e;
            bad += !w.destroy(old).has_value();
            *m = slot{};
            m->e = *w.spawn(Base{op});
            bad += w.alive(old) || w.template get<X>(old).has_value();
            break;
        }
        }
        if (op % 64 == 63)
            check();
    }
    check();
    return bad;
}
}

export namespace reisa_tests::model {
using namespace reisa_tests::model_detail;

[[=madi::Suite{"model", "every backend and layout agrees with the model"}]] void backends_agree() {
    for (std::uint64_t seed : {0x9E3779B97F4A7C15ULL, 0xD1B54A32D192ED03ULL, 0x2545F4914F6CDD1DULL}) {
        madi::EXPECT!(run_model<X_aos>(seed, 6'000) == 0u);
        madi::EXPECT!(run_model<X_soa>(seed, 6'000) == 0u);
        madi::EXPECT!(run_model<X_aosoa>(seed, 6'000) == 0u);
        madi::EXPECT!(run_model<X_split>(seed, 6'000) == 0u);
        madi::EXPECT!(run_model<X_sparse>(seed, 6'000) == 0u);
        madi::EXPECT!(run_model<X_rare>(seed, 6'000) == 0u);
    }
}
}
