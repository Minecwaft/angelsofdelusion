module madi;
import std;
import hoshino;
import :state;

namespace madi::detail {
namespace {
struct worker {
    madi::detail::child_mapping page{};
    hoshino::win32::owned_handle job, process;
    std::wstring shard;
    bool timed_out = false;
};

std::wstring arg(std::wstring_view name, std::uint64_t value) {
    return std::wstring(L" ") + std::wstring(name) + L"=" + std::to_wstring(value);
}

bool start_child(worker &w, std::uint64_t resume_at) {
    w.page->clear();
    std::wstring extra = L" --child" + arg(L"--map", w.page.handle_value()) +
                         arg(L"--resume-at", resume_at) + w.shard;
    if (state.opt.shuffle)
        extra += arg(L"--seed", state.seed);
    auto process = hoshino::win32::spawn(hoshino::win32::self_path(), child_command(extra), w.job.get());
    if (!process)
        return false;
    w.process = std::move(*process);
    w.timed_out = false;
    return true;
}

// Called after a resume-mode child exits. Returns the position to resume at, or nothing when
// the worker is finished.
std::optional<std::uint64_t> child_exited(worker &w) {
    auto &pg = *w.page;
    auto status = hoshino::win32::exit_code(w.process.get());
    w.process.reset();
    absorb(pg);
    if (pg.done.load(std::memory_order_acquire))
        return std::nullopt;
    auto position = pg.position.load(std::memory_order_acquire);
    if (position <= pg.finished.load(std::memory_order_acquire)) {
        state.infrastructure_error = true; // died outside any case: startup or teardown
        return std::nullopt;
    }
    const auto &c = *state.prog->cases[pg.case_index.load(std::memory_order_relaxed)].info;
    count_outcome(c, {w.timed_out ? outcome::timed_out : outcome::faulted, status, 0});
    return position; // positions are 1-based: this is the next 0-based position
}
}

int supervise() noexcept {
    if (!state.out.start({.total = state.sequence.size(), .verbose = state.opt.verbose, .child = false,
                          .supervising = true, .output = state.opt.output})) {
        // A reporter that needs every case in one process (junit) refuses a supervised run.
        (void)hoshino::win32::write(hoshino::win32::stream::error, "madi: the reporter cannot run under --isolate, --jobs or --timeout\n");
        return 2;
    }
    const bool each = state.opt.isolate == isolation::each;
    std::vector<worker> workers(each ? 0 : state.opt.jobs);
    for (std::size_t i = 0; i < workers.size(); ++i) {
        auto page = madi::detail::child_mapping::create(true);
        auto job = hoshino::win32::create_job();
        if (!page || !job)
            return 2;
        workers[i].page = std::move(*page);
        workers[i].job = std::move(*job);
        if (workers.size() > 1)
            workers[i].shard = L" --shard=" + std::to_wstring(i) + L"/" + std::to_wstring(workers.size());
        if (!start_child(workers[i], 0))
            return 2;
    }
    for (;;) {
        std::vector<hoshino::win32::handle> live;
        std::vector<std::size_t> owner;
        for (std::size_t i = 0; i < workers.size(); ++i)
            if (workers[i].process)
                live.push_back(workers[i].process.get()), owner.push_back(i);
        if (live.empty())
            break;
        auto signaled = hoshino::win32::wait_any(live, 10);
        // The child publishes the timeout and start time before the parent enforces the deadline.
        for (auto i : owner) {
            auto &w = workers[i];
            auto &pg = *w.page;
            if (w.timed_out)
                continue;
            const auto position = pg.position.load(std::memory_order_acquire);
            if (position <= pg.finished.load())
                continue;
            const auto limit = pg.timeout_ms.load(std::memory_order_relaxed);
            const auto started = pg.started.load(std::memory_order_relaxed);
            const auto now = madi::detail::qpc();
            if (!limit || now <= started || pg.position.load(std::memory_order_acquire) != position)
                continue;
            if (madi::detail::qpc_to_ns(now - started) > std::uint64_t{limit} * 1'000'000) {
                w.timed_out = true;
                hoshino::win32::terminate(w.job.get(), hoshino::win32::timeout_status);
            }
        }
        if (signaled == hoshino::win32::wait_timeout)
            continue;
        auto &w = workers[owner[signaled]];
        if (auto resume = child_exited(w))
            if (!start_child(w, *resume))
                state.infrastructure_error = true;
    }
    workers.clear();
    // Cases that run alone: everything with --isolate=each, otherwise only cases with a death
    // expectation or a time limit (resume-mode children skip them).
    for (auto i : state.sequence)
        if (each || state.prog->cases[i].info->alone)
            run_alone(i);
    bool reported = state.out.finish(make_summary());
    if (!reported || state.infrastructure_error)
        return 2;
    return state.failed_cases ? 1 : 0;
}

void run_alone(std::uint32_t index) noexcept {
    const auto &c = *state.prog->cases[index].info;
    auto page = madi::detail::child_mapping::create(true);
    auto job = hoshino::win32::create_job();
    if (!page || !job) {
        state.infrastructure_error = true;
        return;
    }
    auto &pg = **page;
    pg.clear();
    auto extra = L" --child" + arg(L"--map", page->handle_value()) + arg(L"--only", index);
    const auto started = madi::detail::qpc();
    auto process = hoshino::win32::spawn(hoshino::win32::self_path(), child_command(extra), job->get());
    if (!process) {
        state.infrastructure_error = true;
        return;
    }
    const std::uint32_t limit = c.timeout_ms ? c.timeout_ms : state.opt.timeout_ms;
    bool timed_out = false;
    hoshino::win32::handle h = process->get();
    if (hoshino::win32::wait_any({&h, 1}, limit ? limit : 0xFFFFFFFFu) == hoshino::win32::wait_timeout) {
        timed_out = true;
        hoshino::win32::terminate(job->get(), hoshino::win32::timeout_status);
        hoshino::win32::wait_any({&h, 1}, 0xFFFFFFFFu);
    }
    const auto status = hoshino::win32::exit_code(h);
    const auto elapsed = madi::detail::qpc_to_ns(madi::detail::qpc() - started);
    const bool completed = pg.done.load(std::memory_order_acquire) != 0;
    const auto assertions = pg.assertions.load(std::memory_order_relaxed);
    const auto exceptions = pg.exceptions.load(std::memory_order_relaxed);
    state.assertions += assertions;
    state.exceptions += exceptions;
    state.dropped += pg.dropped.load(std::memory_order_relaxed);
    const auto child_passed = pg.passed.load(std::memory_order_relaxed);
    const auto child_failed = pg.failed.load(std::memory_order_relaxed);

    if (timed_out) {
        count_outcome(c, {outcome::timed_out, status, elapsed});
    } else if (c.expect != death::none) {
        // The child reported its own assertions; the case passes only if it died as expected
        // without failing one.
        bool died_right = !completed && status == c.expect_code && !assertions && !exceptions;
        if (c.expect == death::exit && completed && status == c.expect_code && !assertions && !exceptions)
            died_right = true;
        count_outcome(c, {died_right ? outcome::passed : outcome::wrong_death, status, elapsed});
    } else if (completed) {
        // An ordinary case with a time limit that finished: the child's verdict stands.
        state.passed += child_passed;
        state.failed_cases += child_failed;
        if (state.every_case)
            state.out.case_ended(c, {child_failed ? outcome::failed : outcome::passed, 0, elapsed});
    } else {
        count_outcome(c, {outcome::faulted, status, elapsed});
    }
}
}
