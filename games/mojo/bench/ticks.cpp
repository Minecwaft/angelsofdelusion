import mojo.readiness;
import hoshino.legacy_hash;
import madi.bench;

// The allocation wrapper updates this counter on the calling worker. Starting
// a full OS profiling session inside a hot Reisa chunk is forbidden.
extern "C" constinit thread_local std::uint64_t madi_alloc_calls;

namespace {
using namespace readiness;
using timer = std::chrono::steady_clock;
double ns(timer::time_point a, timer::time_point b) {
    return std::chrono::duration<double, std::nano>(b - a).count();
}
hoshino::hash128 fingerprint(const World &w, bool old) {
    if (!old)
        return reisa::world_hash(w);
    legacy::lane_hasher h(0, reisa::hashed_size(w));
    reisa::feed_hashed_state(w, h);
    return h.finish();
}
// Isolate hot-cache hashing from the restore, navigation and transport costs.
bool digests(unsigned n, scenario kind) {
    auto f = frame::open(n, kind);
    if (!f)
        return false;
    for (unsigned i = 1; i <= 4; ++i)
        if (!f->step(input(i), i) || !f->replicate())
            return false;
    auto bytes = std::as_bytes(std::span(f->image));
    auto time = [&](std::string_view name, auto old, auto current) {
        auto result = madi::bench::measure_pair(old, current,
                                             madi::bench::adaptive{.epochs = 31,
                                                                .min_time = std::chrono::microseconds(500),
                                                                .max_time = std::chrono::seconds(110),
                                                                .resamples = 4096});
        if (!result || result->subject.epochs != 31 || !(result->ratio_ci_low > 0))
            return false;
        std::println("{},{},{},{},{},{}", name, result->baseline.ns_per_op, result->subject.ns_per_op,
                     result->ratio, result->ratio_ci_low, result->ratio_ci_high);
        return true;
    };
    return time(
               "world", [&] { madi::bench::do_not_optimize!(fingerprint(f->w, true)); },
               [&] { madi::bench::do_not_optimize!(fingerprint(f->w, false)); }) &&
           time(
               "image", [&] { madi::bench::do_not_optimize!(legacy::state_hash128(bytes)); },
               [&] { madi::bench::do_not_optimize!(hoshino::state_hash128(bytes)); });
}
bool measure(unsigned n, scenario kind, unsigned policy, bool smoke) {
    auto a = frame::open(n, kind), b = frame::open(n, kind);
    if (!a || !b)
        return false;
    workers pool;
    if (policy) {
        auto p = hoshino::executor::open({.workers = 3});
        if (!p)
            return false;
        pool.pool = std::move(*p);
        pool.parallel_motion = policy & 1;
        pool.parallel_fields = policy & 2;
    }
    auto jobs = policy ? &pool : nullptr;
    auto size = a->save();
    if (!size)
        return false;
    std::vector<std::byte> initial(a->checkpoint.begin(), a->checkpoint.begin() + *size);
    std::array<mojo::input_packet, 32> history{};
    for (unsigned i = 0; i < 32; ++i)
        history[i] = input(i + 1);
    for (unsigned i = 0; i < 32; ++i) {
        if (!a->step(history[i], i + 1) || !b->step(history[i], i + 1, jobs) ||
            reisa::world_hash(a->w) != reisa::world_hash(b->w) || !a->replicate() || !b->replicate() ||
            a->image != b->image || !std::ranges::equal(b->decoded, std::as_bytes(std::span(b->image))))
            return false;
        a->base.swap(a->decoded);
        b->base.swap(b->decoded);
    }
    // Each paired operation starts from identical state, including the delta base.
    bool ok = true;
    auto episode = [&](frame &f, bool old, workers *team) {
        if (!reisa::restore_state(f.w, initial)) {
            ok = false;
            return;
        }
        std::ranges::fill(f.base, std::byte{});
        for (unsigned i = 0; i < 4; ++i) {
            if (!f.step(history[i], i + 1, team) || !f.save() || !f.replicate()) {
                ok = false;
                return;
            }
            auto h = fingerprint(f.w, old);
            auto view = std::as_bytes(std::span(f.image));
            auto wire = old ? legacy::state_hash128(view) : hoshino::state_hash128(view);
            madi::bench::do_not_optimize!(h);
            madi::bench::do_not_optimize!(wire);
            f.base.swap(f.decoded);
        }
    };
    auto baseline = [&] { episode(*a, !policy, nullptr); };
    auto subject = [&] { episode(*b, false, jobs); };
    baseline();
    subject();
    auto ca = madi::bench::count(baseline), cb = madi::bench::count(subject);
    if (!ok || !ca || !cb || !ca->allocations_tracked || !cb->allocations_tracked || ca->allocations ||
        cb->allocations)
        return false;
    auto pair = madi::bench::measure_pair(baseline, subject,
                                       madi::bench::adaptive{.epochs = smoke ? 3uz : 31uz,
                                                          .min_time = std::chrono::microseconds(smoke ? 20 : 500),
                                                          .max_time = std::chrono::seconds(110),
                                                          .resamples = smoke ? 100uz : 4096uz});
    if (!ok || !pair || pair->subject.epochs != (smoke ? 3 : 31) || !(pair->ratio_ci_low > 0) ||
        reisa::world_hash(a->w) != reisa::world_hash(b->w) || a->base != b->base)
        return false;
    std::println("pair,{},{},{},{},{},{},{},{},{}", pair->baseline.ns_per_op / 4, pair->subject.ns_per_op / 4,
                 pair->ratio, pair->ratio_ci_low, pair->ratio_ci_high, ca->thread_cycles, cb->thread_cycles,
                 ca->allocations, cb->allocations);
    std::vector<double> ticks;
    std::array<double, 5> sums{};
    std::size_t bytes = 0, snapshot = 0;
    unsigned runs = smoke ? 8 : 128;
    ticks.reserve(runs);
    for (unsigned t = 5; t < 5 + runs; ++t) {
        auto pad = input(t);
        auto t0 = timer::now();
        if (!b->decide(t))
            return false;
        auto t1 = timer::now();
        if (!b->move(pad, t, jobs))
            return false;
        auto t2 = timer::now();
        auto saved = b->save();
        if (!saved)
            return false;
        auto t3 = timer::now();
        auto h = reisa::world_hash(b->w);
        madi::bench::do_not_optimize!(h);
        auto t4 = timer::now();
        if (!b->replicate())
            return false;
        auto digest = hoshino::state_hash128(std::as_bytes(std::span(b->image)));
        madi::bench::do_not_optimize!(digest);
        b->base.swap(b->decoded);
        auto t5 = timer::now();
        ticks.push_back(ns(t0, t5));
        sums[0] += ns(t0, t1);
        sums[1] += ns(t1, t2);
        sums[2] += ns(t2, t3);
        sums[3] += ns(t3, t4);
        sums[4] += ns(t4, t5);
        bytes += b->sent;
        snapshot += *saved;
    }
    std::ranges::sort(ticks);
    auto misses = [&](unsigned hz) { return std::ranges::count_if(ticks, [&](double d) { return d * hz > 1e9; }); };
    std::println("tick,{},{},{},{},{},{},{},{},{},{},{},{},{},{},{}", runs, ticks[(runs - 1) / 2],
                 ticks[(runs * 95 + 99) / 100 - 1], ticks[(runs * 99 + 99) / 100 - 1], misses(60), misses(120),
                 misses(240), sums[0] / runs, sums[1] / runs, sums[2] / runs, sums[3] / runs, sums[4] / runs,
                 snapshot / runs, bytes / runs, reisa::hashed_size(b->w));
    if (!reisa::restore_state(a->w, initial))
        return false;
    unsigned done = 0;
    for (unsigned depth : {1, 4, 8, 16, 32}) {
        while (done < depth) {
            if (!a->step(history[done], done + 1))
                return false;
            ++done;
        }
        std::array<double, 5> samples{};
        for (auto &d : samples) {
            auto start = timer::now();
            if (!reisa::restore_state(b->w, initial))
                return false;
            for (unsigned i = 0; i < depth; ++i) {
                if (!b->step(history[i], i + 1, jobs) || !b->save())
                    return false;
                auto h = reisa::world_hash(b->w);
                madi::bench::do_not_optimize!(h);
            }
            d = ns(start, timer::now());
            if (reisa::world_hash(a->w) != reisa::world_hash(b->w))
                return false;
        }
        std::ranges::sort(samples);
        std::println("replay,{},{},{}", depth, samples[2], samples.back());
    }
    // Separate passes keep clock reads and per-thread allocation audits out
    // of both the paired comparison and the latency distribution.
    double utilization = 0;
    std::atomic<unsigned> callbacks{}, failures{};
    if (jobs) {
        const auto caller = std::this_thread::get_id();
        std::atomic<std::uint64_t> busy{};
        auto timed = [&](auto fn) {
            if (std::this_thread::get_id() == caller) {
                fn();
                return;
            }
            const auto begin = timer::now();
            fn();
            const auto elapsed = timer::now() - begin;
            busy.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count(),
                           std::memory_order_relaxed);
        };
        if (!madi::bench::allocations_tracked())
            return false;
        auto audit = [&](auto fn) {
            const auto start = madi_alloc_calls;
            fn();
            if (madi_alloc_calls != start)
                ++failures;
            ++callbacks;
        };
        if (!reisa::restore_state(b->w, initial))
            return false;
        std::ranges::fill(b->base, std::byte{});
        const auto start = timer::now();
        for (unsigned i = 0; i < history.size(); ++i) {
            if (!b->decide(i + 1) || !b->move(history[i], i + 1, jobs, &timed) || !b->save() || !b->replicate())
                return false;
            auto h = reisa::world_hash(b->w);
            auto digest = hoshino::state_hash128(std::as_bytes(std::span(b->image)));
            madi::bench::do_not_optimize!(h);
            madi::bench::do_not_optimize!(digest);
            b->base.swap(b->decoded);
        }
        utilization = 100.0 * busy.load() / (ns(start, timer::now()) * jobs->pool->workers());
        if (reisa::world_hash(a->w) != reisa::world_hash(b->w))
            return false;
        for (unsigned t = 33; t <= 36; ++t)
            if (!b->decide(t) || !b->move(input(t), t, jobs, &audit))
                return false;
        if (failures || !callbacks)
            return false;
    }
    std::println("workers,{},{}", utilization, callbacks.load());
    return true;
}
}
int main(int argc, char **argv) {
    if (argc < 4)
        return 2;
    for (unsigned i = 0; i < readiness::names.size(); ++i)
        if (std::string_view(argv[1]) == readiness::names[i]) {
            unsigned n = std::strtoul(argv[2], nullptr, 10), p = std::strtoul(argv[3], nullptr, 10);
            if (n && n <= 262144 && p == 0 && argc == 5 && std::string_view(argv[4]) == "digests")
                return digests(n, readiness::scenario(i)) ? 0 : 1;
            if (n && n <= 262144 && p <= 3)
                return measure(n, readiness::scenario(i), p, argc > 4) ? 0 : 1;
        }
    return 2;
}
