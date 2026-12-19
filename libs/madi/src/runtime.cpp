module madi;
import hoshino;
import std;
import :state;

namespace madi::detail {
run_state state;

namespace {
constinit thread_local bool runner_thread = false;
const case_info no_case{"<none>", "<none>", nullptr, 0, 0, 0, 0, death::none, false};
const case_info &active_case() noexcept { return state.active ? *state.active : no_case; }

enum class record_kind : unsigned char { plain, compare, match, contract };
struct worker_record {
    std::atomic<bool> ready;
    record_kind kind;
    const char *file;
    unsigned line;
    const char *expression;
    const char *pattern;
    std::uint16_t first_length, second_length;
    char text[224];
};
inline constexpr std::uint32_t worker_capacity = 4096;
worker_record worker_records[worker_capacity];
std::atomic<std::uint32_t> worker_claimed{0}, worker_dropped{0};

void mark_failed() noexcept {
    if (!state.this_failed) {
        state.this_failed = true;
        ++state.failed_cases;
    }
}
void on_failure() noexcept {
    if (state.opt.break_on_failure)
        std::breakpoint_if_debugging();
}
void report(const failure &f) noexcept {
    mark_failed();
    ++state.assertions;
    if (state.page)
        state.page->assertions.store(state.assertions, std::memory_order_relaxed);
    if (state.out)
        state.out.assertion_failed(active_case(), f);
    on_failure();
}
void drain_workers() noexcept {
    auto claimed = worker_claimed.load(std::memory_order_acquire);
    if (!claimed)
        return;
    auto n = std::min(claimed, worker_capacity);
    for (std::uint32_t i = 0; i < n; ++i) {
        auto &r = worker_records[i];
        while (!r.ready.load(std::memory_order_acquire))
            std::this_thread::yield(); // workers are joined before the case returns
        std::string_view first(r.text, r.first_length), second(r.text + r.first_length, r.second_length);
        failure f{r.file, r.line, r.expression};
        if (r.kind == record_kind::compare)
            f.left = first, f.right = second;
        if (r.kind == record_kind::match)
            f.pattern = r.pattern, f.value = first;
        f.contract = r.kind == record_kind::contract;
        report(f);
        r.ready.store(false, std::memory_order_relaxed);
    }
    if (auto dropped = worker_dropped.exchange(0, std::memory_order_relaxed)) {
        mark_failed();
        state.dropped += dropped;
        state.assertions += dropped;
    }
    worker_claimed.store(0, std::memory_order_release);
}
void enqueue(record_kind kind, const char *file, unsigned line, const char *expression, const char *pattern,
             std::string_view first, std::string_view second) noexcept {
    auto slot = worker_claimed.fetch_add(1, std::memory_order_relaxed);
    if (slot >= worker_capacity) {
        worker_dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    auto &r = worker_records[slot];
    r.kind = kind;
    r.file = file;
    r.line = line;
    r.expression = expression;
    r.pattern = pattern;
    // Values share the inline text; each keeps at most half of it.
    auto keep = [](std::string_view s) { return s.substr(0, sizeof(worker_record::text) / 2); };
    first = keep(first);
    second = keep(second);
    std::memcpy(r.text, first.data(), first.size());
    std::memcpy(r.text + first.size(), second.data(), second.size());
    r.first_length = static_cast<std::uint16_t>(first.size());
    r.second_length = static_cast<std::uint16_t>(second.size());
    r.ready.store(true, std::memory_order_release);
}

std::expected<options, std::string> parse(int argc, char **argv) {
    auto read = []<class T>(T &value, auto attached, auto &take) {
        if constexpr (std::same_as<T, isolation>) {
            if (!attached || attached->empty()) { value = isolation::crash; return true; }
        }
        return hoshino::cli::read_value{}(value, attached, take);
    };
    auto o = hoshino::cli::parse<options>(argc, argv, read) ?? [](auto e) {
        return std::string(e.what) + " " + std::string(e.argument);
    };
    if (o.repeat == 0 || o.jobs == 0)
        return std::unexpected(std::string("--repeat and --jobs need a positive count"));
    if (o.jobs > 1 && o.shard)
        return std::unexpected(std::string("--jobs and --shard cannot be combined"));
    if (o.jobs > 64)
        return std::unexpected(std::string("--jobs is limited to 64"));
    return o;
}

bool selected(const case_info &c, std::uint32_t index) {
    const auto &o = state.opt;
    if (o.shard && index % o.shard->count != o.shard->index)
        return false;
    std::string full = std::string(c.suite) + "/" + c.name;
    return engine::selects(o.filter, o.tag, o.exclude_tag, full, c.tag_list());
}
void build_order() {
    const auto &p = *state.prog;
    std::vector<std::uint32_t> chosen;
    state.mask.assign((p.count + 63) / 64 + 1, 0);
    for (std::uint32_t i = 0; i < p.count; ++i) {
        if (selected(*p.cases[i].info, i)) {
            chosen.push_back(i);
            state.mask[i / 64] |= std::uint64_t{1} << (i % 64);
        }
    }
    state.seed = state.opt.seed ? *state.opt.seed : madi::detail::qpc();
    hoshino::rng rng{state.seed};
    for (std::uint32_t r = 0; r < state.opt.repeat; ++r) {
        if (state.opt.shuffle)
            for (std::size_t i = chosen.size(); i > 1; --i)
                std::swap(chosen[i - 1], chosen[rng.next() % i]);
        state.sequence.insert(state.sequence.end(), chosen.begin(), chosen.end());
    }
}

int list_cases() {
    std::string out;
    const auto once = state.sequence.size() / state.opt.repeat;
    for (std::size_t k = 0; k < once; ++k) {
        const auto &c = *state.prog->cases[state.sequence[k]].info;
        out += c.suite;
        out += '/';
        out += c.name;
        if (c.tag_count) {
            out += " [";
            for (std::uint32_t t = 0; t < c.tag_count; ++t) {
                if (t)
                    out += ',';
                out += c.tags[t];
            }
            out += ']';
        }
        out += '\n';
    }
    return hoshino::win32::write(hoshino::win32::stream::output, out) ? 0 : 2;
}

int finish_run() noexcept {
    drain_workers();
    bool reported = state.out.finish(make_summary());
    runner_thread = false;
    if (!reported || state.infrastructure_error)
        return 2;
    return state.failed_cases ? 1 : 0;
}

void run_index(std::uint32_t i) noexcept {
    const auto &entry = state.prog->cases[i];
    if (entry.info->alone)
        run_alone(i);
    else
        entry.run();
}

// A child of a supervising parent: run the sequence from --resume-at (or the --only case),
// publishing progress and counters through the shared page. The parent summarizes.
int child_main() noexcept {
    hoshino::win32::quiet_faults();
    auto page = madi::detail::child_mapping::open(state.opt.map);
    if (!page)
        return 2;
    state.page = std::move(*page);
    auto &pg = *state.page;
    if (!state.out.start({.total = state.sequence.size(), .verbose = state.opt.verbose, .child = true,
                          .supervising = false, .output = state.opt.output}))
        return 2;
    auto run_at = [&](std::uint64_t position, std::uint32_t index) {
        const auto &c = *state.prog->cases[index].info;
        pg.case_index.store(index, std::memory_order_relaxed);
        pg.timeout_ms.store(c.timeout_ms ? c.timeout_ms : state.opt.timeout_ms, std::memory_order_relaxed);
        pg.started.store(madi::detail::qpc(), std::memory_order_relaxed);
        pg.position.store(position + 1, std::memory_order_release);
        state.prog->cases[index].run();
        pg.finished.store(position + 1, std::memory_order_release);
    };
    if (state.opt.only) {
        if (*state.opt.only >= state.prog->count)
            return 2;
        run_at(0, *state.opt.only);
    } else {
        for (std::uint64_t p = state.opt.resume_at; p < state.sequence.size(); ++p) {
            auto index = state.sequence[p];
            if (state.prog->cases[index].info->alone) {
                pg.finished.store(p + 1, std::memory_order_release); // the parent runs these alone
                continue;
            }
            run_at(p, index);
        }
    }
    state.prog->teardown();
    drain_workers();
    pg.assertions.store(state.assertions, std::memory_order_relaxed);
    pg.dropped.store(state.dropped, std::memory_order_relaxed);
    bool reported = state.out.finish(make_summary());
    pg.done.store(reported ? 1 : 0, std::memory_order_release);
    return reported ? 0 : 2;
}

void write_error(std::string_view message) noexcept {
    std::string line = "madi: ";
    line += message;
    line += '\n';
    (void)hoshino::win32::write(hoshino::win32::stream::error, line);
}
}

summary make_summary() noexcept {
    return {state.passed, state.failed_cases, state.assertions, state.exceptions, state.faults,
            state.timeouts, state.dropped, state.opt.shuffle ? state.seed : 0, state.opt.shuffle};
}

void count_outcome(const case_info &c, const case_result &r) noexcept {
    if (r.result == outcome::passed) {
        ++state.passed;
        // Only a death case passes here, and its child died before it could report the end.
        if (state.report_all && state.out)
            state.out.case_ended(c, r);
        return;
    }
    ++state.failed_cases;
    if (r.result == outcome::faulted)
        ++state.faults;
    if (r.result == outcome::timed_out)
        ++state.timeouts;
    if (state.out)
        state.out.case_ended(c, r);
}

void absorb(const madi::detail::child_page &pg) noexcept {
    state.passed += pg.passed.load(std::memory_order_relaxed);
    state.failed_cases += pg.failed.load(std::memory_order_relaxed);
    state.assertions += pg.assertions.load(std::memory_order_relaxed);
    state.exceptions += pg.exceptions.load(std::memory_order_relaxed);
    state.dropped += pg.dropped.load(std::memory_order_relaxed);
}

std::wstring child_command(std::wstring_view extra) {
    auto quote = [](std::wstring_view s) {
        std::wstring out = L"\"";
        std::size_t slashes = 0;
        for (wchar_t c : s) {
            if (c == L'\\') {
                ++slashes;
                continue;
            }
            out.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
            slashes = 0;
            out += c;
        }
        out.append(slashes * 2, L'\\');
        out += L'"';
        return out;
    };
    std::wstring command = quote(hoshino::win32::self_path());
    for (int i = 1; i < state.argc; ++i) {
        // Supervisor options stay with the parent; it passes each child its own --shard.
        std::string_view arg = state.argv[i];
        auto name = arg.substr(0, arg.find('='));
        if (name == "--jobs" || name == "--isolate") {
            if (name == "--jobs" && name.size() == arg.size())
                ++i; // "--jobs N"
            continue;
        }
        command += L' ';
        command += quote(madi::detail::widen(state.argv[i]));
    }
    command += extra;
    return command;
}

void begin_case(const case_info &info) noexcept {
    state.active = &info;
    state.this_failed = false;
    if (state.report_all) {
        state.case_start = madi::detail::qpc();
        state.out.case_started(info);
    }
}

void end_case(const case_info &info) noexcept {
    drain_workers();
    if (!state.this_failed)
        ++state.passed;
    // Failed cases also reach the reporter, so buffered failure lines go out at the boundary.
    if (state.report_all || state.this_failed) [[unlikely]]
        state.out.case_ended(info, {state.this_failed ? outcome::failed : outcome::passed, 0,
                                    state.report_all ? madi::detail::qpc_to_ns(madi::detail::qpc() - state.case_start) : 0});
    if (auto *pg = state.page.get()) [[unlikely]] {
        pg->passed.store(state.passed, std::memory_order_relaxed);
        pg->failed.store(state.failed_cases, std::memory_order_relaxed);
        pg->assertions.store(state.assertions, std::memory_order_relaxed);
        pg->exceptions.store(state.exceptions, std::memory_order_relaxed);
        pg->dropped.store(state.dropped, std::memory_order_relaxed);
    }
}

void caught() noexcept {
    mark_failed();
    ++state.exceptions;
    try {
        throw;
    } catch (const std::exception &e) {
        state.out.case_crashed(active_case(), e.what());
    } catch (...) {
        state.out.case_crashed(active_case(), "unknown C++ exception");
    }
    on_failure();
}

void failed(const site &s) noexcept {
    if (runner_thread)
        report({s.file, s.line, s.expression});
    else
        enqueue(record_kind::plain, s.file, s.line, s.expression, nullptr, {}, {});
}

void failed_compare(const site &s, printer_fn left, const void *l, printer_fn right, const void *r) noexcept {
    char left_text[512], right_text[512];
    text_buffer lb{left_text, sizeof left_text}, rb{right_text, sizeof right_text};
    left(l, lb);
    right(r, rb);
    if (lb.truncated)
        lb.used = std::min(lb.used, lb.capacity - 3), lb.put("...");
    if (rb.truncated)
        rb.used = std::min(rb.used, rb.capacity - 3), rb.put("...");
    if (runner_thread) {
        failure f{s.file, s.line, s.expression};
        f.left = lb.view();
        f.right = rb.view();
        report(f);
    } else {
        enqueue(record_kind::compare, s.file, s.line, s.expression, nullptr, lb.view(), rb.view());
    }
}

void failed_match(const site &s, printer_fn value, const void *v) noexcept {
    char text[512];
    text_buffer b{text, sizeof text};
    value(v, b);
    if (b.truncated)
        b.used = std::min(b.used, b.capacity - 3), b.put("...");
    if (runner_thread) {
        failure f{s.file, s.line, s.expression};
        f.pattern = s.pattern;
        f.value = b.view();
        report(f);
    } else {
        enqueue(record_kind::match, s.file, s.line, s.expression, s.pattern, b.view(), {});
    }
}

int run(int argc, char **argv, const program &p) noexcept {
    state.prog = &p;
    state.argc = argc;
    state.argv = argv;
    auto parsed = parse(argc, argv);
    if (!parsed) {
        write_error(parsed.error());
        return 2;
    }
    if (parsed->help) {
        constexpr std::string_view usage = std::define_static_string(hoshino::cli::usage_of<options>());
        std::print("{}", usage);
        return 0;
    }
    state.opt = std::move(*parsed);
    std::uint32_t chosen = 0;
    if (!state.opt.reporter.empty()) {
        while (chosen < p.reporter_count && state.opt.reporter != p.reporters[chosen].name)
            ++chosen;
        if (chosen == p.reporter_count) {
            write_error("unknown reporter " + std::string(state.opt.reporter));
            return 2;
        }
    }
    build_order();
    if (state.opt.list)
        return list_cases();
    state.out = p.reporters[chosen].make();
    state.every_case = p.reporters[chosen].every_case;
    state.report_all = state.opt.verbose || state.every_case;
    runner_thread = true;
    if (state.opt.child)
        return child_main();
    if (state.opt.jobs > 1 || state.opt.isolate != isolation::off || state.opt.timeout_ms)
        return supervise();
    if (!state.out.start({.total = state.sequence.size(), .verbose = state.opt.verbose, .child = false,
                          .supervising = false, .output = state.opt.output})) {
        write_error("the " + std::string(p.reporters[chosen].name) + " reporter could not start");
        return 2;
    }
    if (!state.opt.shuffle && state.opt.repeat == 1)
        p.direct(state.mask.data());
    else
        for (auto i : state.sequence)
            run_index(i);
    p.teardown();
    return finish_run();
}
}

extern "C++" void handle_contract_violation(const std::contracts::contract_violation &v) {
    using namespace madi::detail;
    auto where = v.location();
    if (runner_thread) {
        report({where.file_name(), static_cast<unsigned>(where.line()), v.comment(), {}, {}, {}, {}, true});
    } else {
        enqueue(record_kind::contract, where.file_name(), static_cast<unsigned>(where.line()), v.comment(),
                nullptr, {}, {});
    }
    // Flush before enforcement can terminate the process.
    if (v.semantic() == std::contracts::evaluation_semantic::observe)
        return;
    if (runner_thread) {
        if (state.out)
            state.out.case_ended(active_case(), {madi::outcome::crashed, 0, 0});
        return;
    }
    char storage[512];
    madi::text_buffer line{storage, sizeof storage};
    char number[16];
    const auto digits = std::to_chars(number, number + sizeof number, where.line()).ptr;
    line.put("madi: contract violated on a worker thread at ");
    line.put(where.file_name());
    line.put(':');
    line.put(std::string_view(number, digits));
    line.put(": ");
    line.put(v.comment());
    line.put('\n');
    (void)hoshino::win32::write(hoshino::win32::stream::error, line.view());
}

namespace madi {
namespace {
constinit char out_buffer[64 * 1024];
constinit std::size_t out_used = 0;

std::string_view decimal(std::span<char, 24> buffer, std::uint64_t v) noexcept {
    auto r = std::to_chars(buffer.data(), buffer.data() + buffer.size(), v);
    return {buffer.data(), r.ptr};
}
}

bool stderr_reporter::flush() noexcept {
    if (!out_used)
        return true;
    bool ok = hoshino::win32::write(hoshino::win32::stream::error, {out_buffer, out_used}).has_value();
    out_used = 0;
    bad_ = bad_ || !ok;
    return ok;
}

void stderr_reporter::record(std::initializer_list<std::string_view> parts) noexcept {
    for (auto part : parts) {
        while (!part.empty()) {
            if (out_used == sizeof out_buffer)
                flush();
            auto n = std::min(part.size(), sizeof out_buffer - out_used);
            std::memcpy(out_buffer + out_used, part.data(), n);
            out_used += n;
            part.remove_prefix(n);
        }
    }
    if (out_used == sizeof out_buffer)
        flush();
    out_buffer[out_used++] = '\n';
    if (child_ || verbose_)
        flush();
}

bool stderr_reporter::start(const run_info &info) noexcept {
    verbose_ = info.verbose;
    child_ = info.child;
    hoshino::win32::on_crash([] noexcept {
        if (out_used)
            (void)hoshino::win32::write(hoshino::win32::stream::error, {out_buffer, out_used});
        out_used = 0;
    });
    return true;
}

void stderr_reporter::case_started(const case_info &c) noexcept {
    record({"LogTestStart suite=", c.suite, " name=", c.name});
}

void stderr_reporter::assertion_failed(const case_info &c, const failure &f) noexcept {
    char line[24];
    record({f.contract ? "LogTestContract suite=" : "LogTestFail suite=", c.suite, " name=", c.name,
            " file=", f.file, " line=", decimal(line, f.line), f.contract ? " predicate=" : " expression=",
            f.expression});
    if (!f.left.empty() || !f.right.empty())
        record({"LogTestValues left=", f.left, " right=", f.right});
    if (!f.pattern.empty())
        record({"LogTestMatch pattern=", f.pattern, " value=", f.value});
}

void stderr_reporter::case_crashed(const case_info &c, std::string_view what) noexcept {
    record({"LogTestCrash suite=", c.suite, " name=", c.name, " exception=", what});
}

void stderr_reporter::case_ended(const case_info &c, const case_result &r) noexcept {
    char a[24], b[16];
    switch (r.result) {
    case outcome::faulted:
        record({"LogTestFault suite=", c.suite, " name=", c.name, " status=", status_text(b, r.status)});
        break;
    case outcome::timed_out:
        record({"LogTestTimeout suite=", c.suite, " name=", c.name, " ms=",
                decimal(a, c.timeout_ms ? c.timeout_ms : detail::state.opt.timeout_ms)});
        break;
    case outcome::wrong_death: {
        char e[16];
        record({"LogTestDeath suite=", c.suite, " name=", c.name,
                c.expect == death::fault ? " expected=fault:" : " expected=exit:",
                status_text(e, c.expect_code), " actual=", status_text(b, r.status)});
        break;
    }
    default:
        if (verbose_)
            record({"LogTestEnd suite=", c.suite, " name=", c.name, " result=", hoshino::reflection::enum_name(r.result),
                    " us=", decimal(a, r.elapsed_ns / 1000)});
        break;
    }
    if (r.result == outcome::crashed)
        flush();
}

bool stderr_reporter::finish(const summary &s) noexcept {
    if (!child_) {
        char p[24], f[24], a[24], e[24], x[24], t[24], d[24], seed[24];
        record({"LogTestSummary passed=", decimal(p, s.passed), " failed=", decimal(f, s.failed),
                " failed_assertions=", decimal(a, s.failed_assertions), " exceptions=", decimal(e, s.exceptions)});
        if (s.faults || s.timeouts || s.dropped_worker_assertions || s.shuffled)
            record({"LogTestTotals faults=", decimal(x, s.faults), " timeouts=", decimal(t, s.timeouts),
                    " dropped_worker_assertions=", decimal(d, s.dropped_worker_assertions), " seed=",
                    decimal(seed, s.seed)});
    }
    return flush() && !bad_;
}
}
