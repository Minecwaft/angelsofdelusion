export module mojo_tests.integration;
import mojo.readiness;
import madi;
import madi.bench;

namespace mojo_tests::integration {
using namespace readiness;
struct [[=sunna::wire{}]] message {
    unsigned tick;
    mojo::input_packet pad;
};
static_assert(sizeof(message) == 32);
inline bool play(scenario mode) {
    // Small deterministic worlds keep the 10000-step proof independent
    // from the stress sizes and timing budgets of the benchmark.
    auto a = frame::open(64, mode), b = frame::open(64, mode), client = frame::open(64, mode);
    auto staging = frame::open(64, mode);
    if (!a || !b || !client || !staging)
        return false;
    sunna::memory_bus bus({.seed = 23,
                           .max_nodes = 2,
                           .capacity = 256,
                           .link = {.loss_ppm = 100000,
                                    .latency = sunna::usec{30000},
                                    .jitter = sunna::usec{20000},
                                    .reorder_ppm = 200000,
                                    .reorder_delay = sunna::usec{40000},
                                    .duplicate_ppm = 100000}});
    auto tx = bus.attach(), rx = bus.attach();
    if (!tx || !rx || !bus.partition(0, 1, sunna::usec{0}, sunna::usec{250000}))
        return false;
    std::vector<std::byte> stream(a->checkpoint.size());
    unsigned rollbacks = 0;
    constexpr std::array depths{1u, 4u, 8u, 16u, 32u};
    bool reordered = false, rejected = false;
    for (unsigned start = 0; start < 10000;) {
        const unsigned depth = std::min(depths[rollbacks % depths.size()], 10000u - start);
        auto saved = client->save();
        if (!saved)
            return false;
        auto checkpoint = std::span(client->checkpoint).first(*saved);
        auto prior = reisa::world_hash(client->w);
        std::array<hoshino::hash128, 32> confirmed{};
        std::array<mojo::input_packet, 32> history{};
        std::array<bool, 32> received{};
        auto present = std::span(received).first(depth);
        unsigned newest = 0;
        for (unsigned i = 0; i < depth; ++i) {
            auto t = start + i + 1;
            auto pad = input(t);
            if (!a->step(pad, t) || !b->step(pad, t) || !client->step({}, t))
                return false;
            confirmed[i] = reisa::world_hash(a->w);
            if (confirmed[i] != reisa::world_hash(b->w) || !a->save() || !a->replicate() ||
                !std::ranges::equal(a->decoded, std::as_bytes(std::span(a->image))))
                return false;
            a->base.swap(a->decoded);
        }
        // Inputs are delivered out of order. Only confirmed packets
        // enter history. Retry lost inputs and ignore duplicate deliveries.
        for (unsigned attempt = 0; attempt < 32 && !std::ranges::all_of(present, std::identity{}); ++attempt) {
            for (unsigned i = 0; i < depth; ++i)
                if (!present[i]) {
                    unsigned t = start + i + 1;
                    message m{t, input(t)};
                    if (!tx->send(rx->local_address(), std::as_bytes(std::span(&m, 1)), {}))
                        return false;
                }
            bus.advance(sunna::usec{100000});
            rx->receive(
                [&](const sunna::datagram_view &d) noexcept {
                    auto m = sunna::decode<message>(d.bytes);
                    if (m && start < m->tick && m->tick <= start + depth) {
                        unsigned i = m->tick - start - 1;
                        if (!present[i]) {
                            reordered |= i < newest;
                            newest = std::max(newest, i);
                        }
                        history[i] = m->pad;
                        present[i] = true;
                    }
                },
                256);
        }
        if (!std::ranges::all_of(present, std::identity{}))
            return false;
        // Only publish after every replayed digest agrees. Inject a bad
        // final digest after 31 successful steps to exercise late failure.
        auto recover = [&] {
            if (!reisa::restore_state(staging->w, checkpoint) || reisa::world_hash(staging->w) != prior)
                return false;
            auto size = reisa::write_hashed_stream(staging->w, stream);
            if (!size || hoshino::state_hash128(std::span(stream).first(*size)) != prior)
                return false;
            for (unsigned i = 0; i < depth; ++i)
                if (!staging->step(history[i], start + i + 1) || reisa::world_hash(staging->w) != confirmed[i])
                    return false;
            client.swap(staging);
            return true;
        };
        if (depth == 32 && !rejected) {
            auto predicted = reisa::world_hash(client->w);
            confirmed.back().lo ^= 1;
            if (recover() || reisa::world_hash(client->w) != predicted)
                return false;
            confirmed.back().lo ^= 1;
            rejected = true;
        }
        if (!recover())
            return false;
        ++rollbacks;
        start += depth;
    }
    // A truncated checkpoint must fail without replacing the last confirmed image.
    auto n = client->save();
    auto last = reisa::world_hash(client->w);
    if (!n || reisa::restore_state(client->w, std::span(client->checkpoint).first(*n - 1)))
        return false;
    return last == reisa::world_hash(client->w) && reordered && rejected && bus.stats().lost &&
           bus.stats().partition_drops && bus.stats().duplicated && !bus.stats().overflow;
}
}
export namespace mojo_tests::integration {
[[=madi::Suite{"integrated", "arena rollback"}]] void arena() { madi::EXPECT!(play(scenario::arena)); }
[[=madi::Suite{"integrated", "coop rollback"}]] void coop() { madi::EXPECT!(play(scenario::coop)); }
[[=madi::Suite{"integrated", "strategy rollback"}]] void strategy() { madi::EXPECT!(play(scenario::strategy)); }
[[=madi::Suite{"integrated", "crowd rollback"}]] void crowd() { madi::EXPECT!(play(scenario::crowd)); }
[[=madi::Suite{"integrated", "replicated rollback"}]] void replication() {
    madi::EXPECT!(play(scenario::replication));
}
[[=madi::Suite{"integrated", "allocation and parallel parity"}]] void parallel() {
    auto pool = hoshino::executor::open({.workers = 3});
    madi::REQUIRE!(pool.has_value());
    workers jobs{std::move(*pool), true, true};
    auto a = frame::open(4096, scenario::crowd), b = frame::open(4096, scenario::crowd);
    madi::REQUIRE!(a && b);
    bool ok = true;
    auto advance = [&] {
        for (unsigned t = 1; t <= 32; ++t) {
            ok &= a->step(input(t), t) && b->step(input(t), t, &jobs) && a->replicate() && b->replicate() &&
                  a->image == b->image && reisa::world_hash(a->w) == reisa::world_hash(b->w) &&
                  b->save().has_value();
        }
    };
    advance();
    auto counts = madi::bench::count(advance);
    madi::EXPECT!(ok);
    madi::REQUIRE!(counts && counts->allocations_tracked);
    madi::EXPECT!(counts->allocations==0);
}
}
