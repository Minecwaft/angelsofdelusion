export module hoshino:jobs;
import std;
import :result;
import :effects;
import :platform;
import :memory;

export namespace hoshino {
enum class cpu_placement : std::uint8_t { any, physical_cores, largest_cache };

using cpu_info = win32::cpu_record;
inline std::uint32_t system_cpus(std::span<cpu_info> out) noexcept { return win32::cpu_topology(out); }

enum class job_error { invalid_argument, reserve_failed, worker_failed, queue_full };
template<class T> using job_result = result<T, job_error>;

namespace jobs {
struct worker {
    hoshino::win32::owned_handle handle;
    void *owner{};
    void (*run)(worker &) noexcept {};
    std::uint32_t cpu{}, set{};
};
inline unsigned long worker_entry(void *p) noexcept {
    auto &w = *static_cast<worker *>(p);
    w.run(w);
    return 0;
}
inline job_result<void> start(worker &w) noexcept {
    w.handle = win32::start_thread(worker_entry, &w, L"hoshino worker")
        ?? [](auto) { return job_error::worker_failed; };
    return {};
}
inline void join(worker &w) noexcept {
    win32::join(w.handle.get());
    w.handle.reset();
}
}

struct executor_options {
    std::uint32_t workers = 0;     // threads besides the caller; 0 runs every job inline
    cpu_placement cpus = cpu_placement::any;
    std::uint32_t first_cpu = ~0u; // pin worker k to logical processor (first_cpu + k * cpu_stride) mod the
                                   // processor count; ~0u = no pinning
    std::uint32_t cpu_stride = 1;  // 2 puts workers on separate physical cores (SMT siblings are adjacent)
};

// The threads behind both executors: the wake epoch, the stop flag and the started workers.
class worker_group {
public:
    alignas(64) std::atomic<std::uint32_t> epoch{0};
    std::atomic<bool> stopping{false};

    worker_group() = default;
    worker_group(const worker_group &) = delete;
    worker_group &operator=(const worker_group &) = delete;
    ~worker_group() { stop(); }

    template <class CpuOf, class SetOf>
    inline job_result<void> start(std::uint32_t count, void *owner, void (*run)(jobs::worker &) noexcept,
                              CpuOf cpu_of, SetOf set_of) noexcept {
        if (workers_ || count > 256) return std::unexpected(job_error::invalid_argument);
        if (count) workers_ = memory::fixed_array<jobs::worker>::open(count) ?? [](auto) { return job_error::reserve_failed; };
        for (std::uint32_t k = 0; k < count; ++k) {
            auto &w = workers_[k];
            w.owner = owner;
            w.cpu = cpu_of(k);
            w.set = set_of(k);
            w.run = run;
            jobs::start(w)??;
            ++count_;
        }
        return {};
    }
    inline job_result<void> start(std::uint32_t count, void *owner, void (*run)(jobs::worker &) noexcept) noexcept {
        constexpr auto none = [](std::uint32_t) noexcept { return 0u; };
        return start(count, owner, run, none, none);
    }
    inline std::uint32_t size() const noexcept { return count_; }
    // Wakes every parked worker after publishing work.
    inline void publish() noexcept {
        epoch.fetch_add(1);
        win32::wake_all(&epoch);
    }
    // Parks the caller while the epoch is still `seen` and no stop was requested.
    inline void park(std::uint32_t seen) noexcept {
        if (epoch.load() == seen && !stopping.load()) win32::wait_on_address(&epoch, &seen, sizeof seen);
    }
    inline void stop() noexcept {
        stopping.store(true);
        publish();
        while (count_) jobs::join(workers_[--count_]);
    }

private:
    memory::fixed_array<jobs::worker> workers_;
    std::uint32_t count_{};
};

template <std::uint32_t MaxJobs> class basic_executor {
    static_assert(MaxJobs >= 1 && MaxJobs <= 4096, "hoshino: an executor holds 1 to 4096 job slots");

public:
    static constexpr std::uint32_t max_jobs = MaxJobs;

    basic_executor() = default;
    basic_executor(const basic_executor &) = delete;
    basic_executor &operator=(const basic_executor &) = delete;
    ~basic_executor() { stop(); }

    // The executor holds the threads' shared state, so it is returned by pointer and never moves.
    inline static job_result<std::unique_ptr<basic_executor>> open(executor_options options = {}) noexcept {
        if (options.workers > 256)
            return std::unexpected(job_error::invalid_argument);
        std::unique_ptr<basic_executor> ex(new (std::nothrow) basic_executor);
        if (!ex) return std::unexpected(job_error::reserve_failed);
        const placement where = plan(options);
        ex->group_.start(options.workers, ex.get(),
            [](jobs::worker &self) noexcept { static_cast<basic_executor *>(self.owner)->work(self.cpu, self.set); },
            [&](std::uint32_t k) noexcept {
                return options.first_cpu == ~0u ? ~0u
                    : (options.first_cpu + k * options.cpu_stride) % win32::logical_processors();
            },
            [&](std::uint32_t k) noexcept { return where.empty() ? ~0u : where[k % where.size()]; })??;
        return ex;
    }

    // The CPU set ids the workers prefer, in assignment order (empty: no preference).
    using placement = std::inplace_vector<std::uint32_t, 256>;
    inline static placement plan(const executor_options &options) noexcept {
        placement out;
        if (options.cpus == cpu_placement::any || options.first_cpu != ~0u)
            return out;
        std::array<cpu_info, 256> cpus;
        const std::uint32_t n = system_cpus(cpus);
        if (n == 0)
            return out;
        // The caller's core (it helps with every job).
        const std::uint32_t here = win32::current_processor();
        std::uint32_t caller_core = ~0u;
        std::array<std::uint32_t, 256> llc_cores{};
        std::array<bool, 256> core_seen{};
        for (std::uint32_t k = 0; k < n; ++k) {
            if (cpus[k].logical == here)
                caller_core = cpus[k].core;
            if (!core_seen[cpus[k].core]) {
                core_seen[cpus[k].core] = true;
                ++llc_cores[cpus[k].llc];
            }
        }
        const auto best_llc = static_cast<std::uint32_t>(std::ranges::max_element(llc_cores) - llc_cores.begin());
        std::array<bool, 256> taken{};
        for (std::uint32_t k = 0; k < n; ++k) {
            const cpu_info &c = cpus[k];
            if (c.core == caller_core || taken[c.core] || c.parked)
                continue;
            if (options.cpus == cpu_placement::largest_cache && c.llc != best_llc)
                continue;
            taken[c.core] = true;
            out.push_back(c.id); // at most one id per core, and there are at most 256 cpus
        }
        return out;
    }

    inline std::uint32_t workers() const noexcept { return group_.size(); }
    // Threads that run items of a job: the workers and the caller.
    inline std::uint32_t concurrency() const noexcept { return workers() + 1; }

    // Runs fn(item) for every item in [0, count) and returns when all have finished.
    template <class Fn> inline void parallel_for(std::uint32_t count, Fn &&fn) {
        if (count == 0)
            return;
        using F = std::remove_reference_t<Fn>;
        auto thunk = +[](void *ctx, std::uint32_t item) { (*static_cast<F *>(ctx))(item); };
        if (count == 1 || !group_.size()) {
            for (std::uint32_t i = 0; i < count; ++i)
                fn(i);
            return;
        }
        job *j = claim_slot();
        if (!j) {
            for (std::uint32_t i = 0; i < count; ++i)
                fn(i);
            return;
        }
        j->run = thunk;
        j->ctx = const_cast<void *>(static_cast<const void *>(std::addressof(fn)));
        j->count = count;
        j->next.store(0, std::memory_order_relaxed);
        j->done.store(0, std::memory_order_relaxed);
        j->state.store(open_state);
        group_.publish();
        // Help: run items of this job, then of any job, until this one is finished.
        while (j->done.load(std::memory_order_acquire) != count) {
            if (!drain(*j) && !run_any())
                __builtin_ia32_pause();
        }
        // Close the slot, let in-flight workers leave, and only then make it claimable again: a
        // worker that passed the open check must never see the next job's half-written fields.
        j->state.store(draining_state);
        while (j->users.load() != 0)
            __builtin_ia32_pause();
        j->state.store(free_state);
    }

private:
    static constexpr std::uint32_t spin_limit = 1u << 12;
    static constexpr std::uint32_t free_state = 0, filling_state = 1, open_state = 2, draining_state = 3;

    struct alignas(64) job {
        std::atomic<std::uint32_t> state{free_state};
        std::atomic<std::uint32_t> users{0};
        // Allow the final unsuccessful claims to pass UINT32_MAX without wrapping.
        std::atomic<std::uint64_t> next{0};
        void (*run)(void *, std::uint32_t) = nullptr;
        void *ctx = nullptr;
        std::uint32_t count = 0;
        alignas(64) std::atomic<std::uint32_t> done{0};
    };
    static_assert(sizeof(job) == 128 && __builtin_offsetof(job, done) == 64);

    inline job *claim_slot() noexcept {
        for (job &j : jobs_) {
            std::uint32_t expected = free_state;
            if (j.state.compare_exchange_strong(expected, filling_state))
                return &j;
        }
        return nullptr;
    }

    // Publication and lifetime require sequential consistency. The work cursor only assigns indices.
    static inline bool drain(job &j) noexcept {
        std::uint32_t ran = 0;
        while (ran < 8 && j.next.load(std::memory_order_relaxed) < j.count) {
            const auto k = j.next.fetch_add(1, std::memory_order_relaxed);
            if (k >= j.count) break;
            // The serial fallback accounts for this exact callable's effects.
            [[=std::meta::effects::accounted]] j.run(j.ctx, static_cast<std::uint32_t>(k));
            ++ran;
        }
        // Every release RMW participates in the release sequence observed
        // by the publisher's final acquire, including partial batches.
        if (ran) j.done.fetch_add(ran, std::memory_order_release);
        return ran != 0;
    }

    inline bool run_any() noexcept {
        for (job &j : jobs_) {
            if (j.state.load() != open_state)
                continue;
            j.users.fetch_add(1);
            bool ran = false;
            if (j.state.load() == open_state)
                ran = drain(j);
            j.users.fetch_sub(1);
            if (ran)
                return true;
        }
        return false;
    }

    inline void work(std::uint32_t cpu, std::uint32_t set) noexcept {
        if (cpu != ~0u)
            (void)win32::pin_thread(cpu); // a hint; an unpinned worker is still correct
        else if (set != ~0u)
            (void)win32::select_cpu_sets(std::span<const std::uint32_t>(&set, 1));
        for (;;) {
            const std::uint32_t seen = group_.epoch.load();
            if (group_.stopping.load())
                return;
            while (run_any()) {
            }
            // Spin briefly to avoid parking between consecutive batches.
            for (std::uint32_t spin = 0; spin < spin_limit && group_.epoch.load(std::memory_order_relaxed) == seen; ++spin)
                __builtin_ia32_pause();
            group_.park(seen);
        }
    }

    inline void stop() noexcept { group_.stop(); }

    std::array<job, max_jobs> jobs_{};
    worker_group group_; // after jobs_: joined before the jobs go away

    static void publish(basic_executor &pool) noexcept {
        pool.parallel_for(2, [](unsigned) noexcept {});
    }
    static void help(basic_executor &pool) noexcept {
        (void)pool.group_.epoch.load();
        (void)pool.run_any();
    }
public:
    static consteval bool check_handoff() {
        return hoshino::shared_access(^^publish, ^^help,
            {^^job::state, ^^job::users, ^^job::next, ^^job::run, ^^job::ctx, ^^job::count,
             ^^job::done, ^^worker_group::epoch},
            {^^job::state, ^^job::run, ^^job::ctx, ^^job::count, ^^worker_group::epoch});
    }
};
static_assert(basic_executor<4>::check_handoff());
using executor = basic_executor<64>;

// A single publisher owns handles and consumes completions. Workers only
// access their slot after claiming it. Cancellation never waits for a worker.
struct job_handle {
    unsigned slot = ~0u;
    std::uint64_t generation{};
    bool operator==(const job_handle&) const = default;
};
template<class Task, unsigned N> class async_executor {
    static_assert(N && N <= 4096);
    enum phase : unsigned { idle, queued, running, ready, abandoned };
    struct alignas(64) header {
        std::atomic<unsigned> state{idle};
        std::uint64_t generation{};
    };
    static_assert(sizeof(header)==64);
    std::array<header,N> meta_{};
    memory::fixed_array<Task> tasks_;
    worker_group group_; // after tasks_: joined before the tasks go away
    [[=hoshino::hot]] static void execute(Task& task) noexcept { task.run(); }
    void run_one(unsigned i) noexcept {
        auto &state=meta_[i].state;
        unsigned expected=queued;
        if (!state.compare_exchange_strong(expected,running)) return;
        execute(tasks_[i]);
        expected=running;
        if (!state.compare_exchange_strong(expected,ready)) state.store(idle);
    }
    void work() noexcept {
        for (;;) {
            const unsigned e=group_.epoch.load();
            if (group_.stopping.load()) return;
            for (unsigned i=0;i<N;++i) run_one(i);
            group_.park(e);
        }
    }
public:
    job_result<void> start(unsigned count) noexcept {
        if (tasks_ || count > 256) return std::unexpected(job_error::invalid_argument);
        tasks_ = memory::fixed_array<Task>::open(N) ?? [](auto) { return job_error::reserve_failed; };
        return group_.start(count, this,
            [](jobs::worker &self) noexcept { static_cast<async_executor *>(self.owner)->work(); });
    }
    ~async_executor() { group_.stop(); }
    // Single producer. Cancelled running jobs retain their slot until the worker exits.
    template<class Prepare> job_result<void> stage(unsigned i,Prepare prepare) noexcept {
        if (!tasks_ || i>=N || meta_[i].state.load()!=idle) return std::unexpected(job_error::queue_full);
        prepare(tasks_[i]);
        return {};
    }
    template<class Prepare> [[=hoshino::hot]] job_result<job_handle> submit(Prepare prepare,unsigned slot=N) noexcept {
        if (!group_.size()) return std::unexpected(job_error::queue_full);
        for (unsigned i=0;i<N;++i) {
            auto& h=meta_[i];
            if (slot!=N && slot!=i) continue;
            if (h.state.load()!=idle || h.generation==~std::uint64_t{}) continue;
            prepare(tasks_[i]);
            ++h.generation;
            h.state.store(queued);
            group_.publish();
            return job_handle{i,h.generation};
        }
        return std::unexpected(job_error::queue_full);
    }
    template<class Consume> [[=hoshino::hot]] bool poll(job_handle id, Consume consume) noexcept {
        if (id.slot>=N) return false;
        auto& h=meta_[id.slot];
        if (h.generation!=id.generation || h.state.load()!=ready) return false;
        consume(std::as_const(tasks_[id.slot]));
        h.state.store(idle);
        return true;
    }
    [[=hoshino::hot]] void cancel(job_handle id) noexcept {
        if (id.slot>=N) return;
        auto& h=meta_[id.slot];
        if (h.generation!=id.generation) return;
        // State can only progress queued -> running -> ready in this interval.
        unsigned expected=queued;
        if (h.state.compare_exchange_strong(expected,idle)) return;
        expected=running;
        if (h.state.compare_exchange_strong(expected,abandoned)) return;
        expected=ready;
        (void)h.state.compare_exchange_strong(expected,idle);
    }
    [[=hoshino::hot]] void invalidate() noexcept {
        for (unsigned i=0;i<N;++i) cancel({i,meta_[i].generation});
    }

private:
    static void publish(async_executor &pool) noexcept {
        auto id=pool.submit([](Task &task) noexcept { task=Task{}; });
        if (id && !pool.poll(*id, [](const Task &) noexcept {})) pool.cancel(*id);
    }
    static void process(async_executor &pool) noexcept {
        (void)pool.group_.epoch.load();
        pool.run_one(0);
    }
public:
    static consteval bool check_handoff() {
        return hoshino::shared_access(^^publish, ^^process,
            {^^header::state, ^^async_executor::tasks_, ^^worker_group::epoch},
            {^^header::generation, ^^worker_group::epoch}, {}, {^^async_executor::tasks_});
    }
};
namespace detail {
struct audit_task {
    unsigned value{};
    void run() noexcept { ++value; }
};
static_assert(async_executor<audit_task, 4>::check_handoff());
}
}
