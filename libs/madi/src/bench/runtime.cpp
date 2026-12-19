module madi.bench;
import std;
import hoshino;
import :state;
import madi;

namespace madi::bench::detail {
run_state state;

// Before main: the TSC when the processor has an invariant one, QPC otherwise.
namespace {
const bool clock_ready = [] {
    if (!use_clock(clock_source::tsc))
        (void)use_clock(clock_source::qpc);
    return true;
}();
}

sample summarize(std::span<const double> per_op, std::uint64_t count, std::size_t warmup, std::size_t resamples,
                 std::uint64_t seed) noexcept {
    const auto d = stats::describe(per_op, resamples, seed);
    const auto n = per_op.size();
    return sample{d.median, d.mad, count, count * n, n,
                  active_clock.overhead * active_clock.ns_per_tick,
                  d.min, d.mean, d.p05, d.p95, d.max, d.ci.low, d.ci.high,
                  d.low_outliers, d.high_outliers, warmup};
}

pair_sample summarize_pair(std::span<const double> baseline, std::span<const double> subject, std::uint64_t count_a,
                           std::uint64_t count_b, std::size_t warmup, std::size_t resamples) noexcept {
    std::array<double, max_epochs> ratios;
    const auto n = baseline.size();
    for (std::size_t i = 0; i < n; ++i)
        ratios[i] = baseline[i] > 0.0 ? subject[i] / baseline[i] : 0.0;
    const auto r = stats::describe(std::span(ratios).first(n), resamples, count_a ^ (count_b << 1));
    return pair_sample{summarize(baseline, count_a, warmup, resamples, count_a),
                       summarize(subject, count_b, warmup, resamples, count_b), r.median, r.ci.low, r.ci.high};
}

using hoshino::cli::usage_error;
std::expected<options, usage_error> parse(int argc, char **argv) noexcept {
    auto read = []<class T>(T &value, auto attached, auto &take) {
        if constexpr (std::same_as<T, std::optional<profile_spec>>) {
            auto name = take(), count = take();
            if (!name || name->empty() || !count) return false;
            auto &p = value.emplace();
            p.name = *name;
            return hoshino::cli::parse_value(*count, p.iterations) && p.iterations;
        } else return hoshino::cli::read_value{}(value, attached, take);
    };
    auto o = hoshino::cli::parse<options>(argc, argv, read)??;
    for (auto [value, name] : {std::pair{o.epochs, "--epochs"}, {o.min_time_us, "--min-time"}, {o.max_time_ms, "--max-time"},
                               {o.repeat, "--repeat"}, {o.iterations, "--iterations"}})
        if (value && !*value)
            return std::unexpected(usage_error{"must be positive:", name});
    if (o.list + o.exact.has_value() + o.profile.has_value() > 1)
        return std::unexpected(usage_error{"choose one of --list, --case and --profile", {}});
    return o;
}

// The usage text, generated from the option annotations.
constexpr std::string_view usage = std::define_static_string(hoshino::cli::usage_of<options>());

void write_error(std::initializer_list<std::string_view> parts) noexcept {
    char storage[512];
    text_buffer line(storage, sizeof storage);
    for (auto p : parts)
        line.put(p);
    line.put('\n');
    (void)hoshino::win32::write(hoshino::win32::stream::error, line.view());
}

// The generated case functions call these; the result waits in `state` until the runtime has
// stopped the case's counters (see run_case).
void finished(const case_info &, const result<sample> &r) noexcept {
    match (r) {
        case {.value: auto &s} => {
            state.kind = outcome::single;
            state.single = s;
        }
        case {.error: auto e} => {
            state.kind = outcome::failed;
            state.failure = e;
        }
    };
}
void finished(const case_info &, const result<pair_sample> &r) noexcept {
    match (r) {
        case {.value: auto &s} => {
            state.kind = outcome::pair;
            state.pair = s;
        }
        case {.error: auto e} => {
            state.kind = outcome::failed;
            state.failure = e;
        }
    };
}

using hoshino::glob;
// "?????" ">" is split so that "??>" is not read as a trigraph (-Wtrigraphs).
static_assert(glob("math/*", "math/dependent") && glob("*typed<?????" ">", "math/typed<float>") &&
              !glob("math/*", "memory/sum") && glob("*", "") && !glob("a?", "a"));

// --filter (repeatable, a leading - excludes), --tag and --exclude-tag, shared with madi's tests.
bool selected(const options &o, const case_entry &e) noexcept {
    const case_info &c = *e.info;
    if (o.exact && *o.exact != c.name)
        return false;
    return engine::selects(o.filter, o.tag, o.exclude_tag, c.name, c.tag_list());
}

const case_entry *find(const program &p, std::string_view name) noexcept {
    for (std::uint32_t i = 0; i < p.count; ++i)
        if (name == p.cases[i].info->name)
            return &p.cases[i];
    return nullptr;
}

struct profile_job {
    const case_entry *entry;
    request req;
};
unsigned long profile_worker(void *context) noexcept {
    const auto &job = *static_cast<const profile_job *>(context);
    job.entry->run(job.req);
    return 0;
}
int profile(const case_entry &entry, std::uint64_t iterations) noexcept {
    profile_job job{&entry, {true, iterations, {}}};
    const auto begin = hoshino::clock::qpc();
    auto tid = hoshino::win32::run_on_thread(&profile_worker, &job);
    const auto end = hoshino::clock::qpc();
    if (!tid) {
        write_error({"cannot start the profiling worker"});
        return 2;
    }
    char storage[128];
    text_buffer line(storage, sizeof storage);
    line.put("MADI_BENCH_WORKER ").put(std::uint64_t{hoshino::win32::process_id()}).put(' ').put(std::uint64_t{*tid});
    line.put(' ').put(static_cast<std::uint64_t>(begin)).put(' ').put(static_cast<std::uint64_t>(end)).put('\n');
    return hoshino::win32::write(hoshino::win32::stream::output, line.view()) ? 0 : 2;
}

struct [[=hoshino::packed{240, 8}]] baseline_record {
    std::array<char, 200> name; // NUL-terminated; longer names are not saved
    double ns_per_op, ci_low_ns, ci_high_ns, mad_ns_per_op;
    std::uint64_t epochs;
};
static_assert(std::is_trivially_copyable_v<baseline_record>);
static_assert(sizeof(baseline_record) == 240 && alignof(baseline_record) == 8);
using baseline_frame = hoshino::envelope<0x424B434Du, 2>; // "MCKB"

struct baseline_writer {
    hoshino::win32::owned_handle file;
    std::vector<baseline_record> records;
};
struct baseline_reader {
    hoshino::win32::mapped_file view{};
    std::span<const baseline_record> records{};
};

// Validates the envelope and returns the records, viewed in place.
std::expected<std::span<const baseline_record>, std::string_view> records_of(std::span<const std::byte> bytes) noexcept {
    const auto opened = baseline_frame::open(bytes);
    if (!opened || opened->version != baseline_frame::version)
        return std::unexpected("not an intact revision 2 madi.bench baseline");
    const auto payload = opened->payload;
    if (payload.size() % sizeof(baseline_record) ||
        reinterpret_cast<std::uintptr_t>(payload.data()) % alignof(baseline_record))
        return std::unexpected("the baseline's payload is not a whole number of aligned records");
    const auto count = payload.size() / sizeof(baseline_record);
    auto *first = std::start_lifetime_as_array<baseline_record>(payload.data(), count);
    const std::span<const baseline_record> records(first, count);
    // compare() reads each name as a C string: a corrupt file must not make it run off the view.
    if (!std::ranges::all_of(records, [](const auto &r) { return std::ranges::contains(r.name, '\0'); }))
        return std::unexpected("a baseline record's name is not terminated");
    return records;
}

constexpr verdict judge(double now_ns, double now_low, double now_high, const baseline_record &then) noexcept {
    const double ratio = then.ns_per_op > 0 ? now_ns / then.ns_per_op : 1.0;
    if (now_low > then.ci_high_ns && ratio > regression_guard)
        return verdict::slower;
    if (now_high < then.ci_low_ns && ratio < 1.0 / regression_guard)
        return verdict::faster;
    return verdict::unchanged;
}

void save(baseline_writer &w, const case_info &c, const sample &s) noexcept {
    const std::string_view name = c.name;
    if (!w.file || name.size() >= baseline_record{}.name.size())
        return;
    baseline_record r{};
    std::ranges::copy(name, r.name.begin());
    r.ns_per_op = s.ns_per_op, r.ci_low_ns = s.ci_low_ns, r.ci_high_ns = s.ci_high_ns;
    r.mad_ns_per_op = s.mad_ns_per_op, r.epochs = s.epochs;
    w.records.push_back(r); // reserved for every selected case when the file was opened
}
bool close_baseline(baseline_writer &w) noexcept {
    if (!w.file)
        return true;
    std::vector<std::byte> image(baseline_frame::size_for(w.records.size() * sizeof(baseline_record)));
    std::memcpy(baseline_frame::payload_of(image).data(), w.records.data(), w.records.size() * sizeof(baseline_record));
    baseline_frame::seal(image);
    const bool ok = !!hoshino::win32::write(w.file.get(), std::string_view(reinterpret_cast<const char *>(image.data()), image.size()));
    w.file.reset();
    return ok;
}

std::optional<baseline_delta> compare(const baseline_reader &r, const case_info &c, const sample &s) noexcept {
    if (!r.view.data)
        return std::nullopt;
    const std::string_view name = c.name;
    for (const auto &rec : r.records)
        if (name == std::string_view(rec.name.data()))
            return baseline_delta{rec.ns_per_op, rec.ns_per_op > 0 ? s.ns_per_op / rec.ns_per_op : 1.0,
                                  judge(s.ns_per_op, s.ci_low_ns, s.ci_high_ns, rec)};
    return baseline_delta{0.0, 0.0, verdict::missing};
}

struct session {
    const options &o;
    request req;
    baseline_writer saved{};
    baseline_reader against{};
};

namespace {
struct case_counting {
    scope counters;
    bool open{}, finished{};
    std::optional<counts> result;
};
constinit case_counting *counting{};
}
void counted_begin() noexcept {
    if (counting && !counting->open && !counting->finished)
        counting->open = counting->counters.start().has_value();
}
void counted_end() noexcept {
    if (!counting || !counting->open)
        return;
    counting->open = false;
    auto c = counting->counters.stop();
    if (!c)
        return;
    if (!counting->result) {
        counting->result = *c;
        return;
    }
    auto &sum = *counting->result;
    sum.ns += c->ns;
    sum.thread_cycles += c->thread_cycles;
    sum.context_switches += c->context_switches;
    sum.allocations += c->allocations;
    sum.frees += c->frees;
    sum.allocated_bytes += c->allocated_bytes;
}
void counted_finish() noexcept {
    counted_end();
    if (counting)
        counting->finished = true;
}

// One case: counters around its measured epochs, then one report with every extra.
void run_case(session &s, const case_entry &e) noexcept {
    state.kind = outcome::none;
    case_extras extras;
    case_counting region;
    counting = s.o.counters ? &region : nullptr;
    e.run(s.req);
    counted_finish(); // a case that failed between the two calls still closes its region
    counting = nullptr;
    extras.counters = region.result;
    const case_info &c = *e.info;
    match (state.kind) {
        case outcome::single => {
            ++state.measured;
            save(s.saved, c, state.single);
            extras.baseline = compare(s.against, c, state.single);
            state.out.case_ended(c, state.single, extras);
        }
        case outcome::pair => {
            ++state.measured;
            save(s.saved, c, state.pair.subject);
            extras.baseline = compare(s.against, c, state.pair.subject);
            state.out.case_compared(c, state.pair, extras);
        }
        case outcome::failed => {
            ++state.failed;
            state.out.case_failed(c, state.failure);
        }
        case outcome::none => {
        }
    };
    if (extras.baseline && extras.baseline->outcome == verdict::slower)
        ++state.regressions;
}

std::string_view compiler_version() noexcept { return __VERSION__; }

int run(int argc, char **argv, const program &p) noexcept {
    state = {};
    auto parsed = parse(argc, argv);
    if (!parsed) {
        write_error({parsed.error().what, parsed.error().argument.empty() ? "" : " ", parsed.error().argument});
        (void)hoshino::win32::write(hoshino::win32::stream::error, usage);
        return 2;
    }
    const options &o = *parsed;
    if (o.help)
        return hoshino::win32::write(hoshino::win32::stream::output, usage) ? 0 : 2;
    if (o.clock) {
        if (auto c = use_clock(*o.clock); !c) {
            write_error({"--clock: ", message(c.error())});
            return 2;
        }
    }
    if (o.profile) {
        const auto *entry = find(p, o.profile->name);
        if (!entry) {
            write_error({"unknown benchmark: ", o.profile->name});
            return 2;
        }
        return profile(*entry, o.profile->iterations);
    }
    if (o.exact && !find(p, *o.exact)) {
        write_error({"unknown benchmark: ", *o.exact});
        return 2;
    }
    if (o.list) {
        char storage[1024];
        text_buffer line(storage, sizeof storage);
        for (std::uint32_t i = 0; i < p.count; ++i) {
            if (!selected(o, p.cases[i]))
                continue;
            line.clear();
            line.put(p.cases[i].info->name).put('\n');
            if (!hoshino::win32::write(hoshino::win32::stream::output, line.view()))
                return 2;
        }
        return 0;
    }
    const reporter_choice *chosen = p.reporters;
    if (!o.reporter.empty()) {
        chosen = nullptr;
        for (std::uint32_t k = 0; k < p.reporter_count; ++k)
            if (o.reporter == p.reporters[k].name)
                chosen = &p.reporters[k];
        if (!chosen) {
            write_error({"unknown reporter: ", o.reporter});
            return 2;
        }
    }
    if (o.cpu) {
        if (auto pinned = hoshino::win32::pin_current_thread(static_cast<std::uint32_t>(*o.cpu)); !pinned) {
            write_error({"--cpu: cannot pin the thread to that processor"});
            return 2;
        }
    }

    session s{o, request{false, o.iterations.value_or(0), {}}};
    auto &settings = s.req.settings;
    if (o.epochs)
        settings.epochs = static_cast<std::size_t>(std::min<std::uint64_t>(*o.epochs, max_epochs + 1));
    if (o.min_time_us)
        settings.min_time = std::chrono::microseconds(*o.min_time_us);
    if (o.max_time_ms)
        settings.max_time = std::chrono::milliseconds(*o.max_time_ms);
    if (o.warmup)
        settings.warmup = static_cast<std::size_t>(*o.warmup);
    if (o.target_mad_percent)
        settings.target_rel_mad = *o.target_mad_percent / 100.0;

    if (o.baseline) {
        auto view = hoshino::win32::widen_utf8(*o.baseline).and_then([](auto path) { return hoshino::win32::map_read(std::filesystem::path(std::move(path))); });
        if (!view) {
            write_error({"--baseline: cannot read ", *o.baseline});
            return 2;
        }
        auto records = records_of(view->bytes());
        if (!records) {
            write_error({"--baseline: ", records.error()});
            return 2;
        }
        s.against = {std::move(*view), *records};
    }
    if (o.save_baseline) {
        auto file = hoshino::win32::create_output(*o.save_baseline);
        if (!file) {
            write_error({"--save-baseline: cannot create ", *o.save_baseline});
            return 2;
        }
        s.saved.file = std::move(*file);
    }
    hoshino::win32::owned_handle output;
    if (!o.output.empty()) {
        auto file = hoshino::win32::create_output(o.output);
        if (!file) {
            write_error({"--output: cannot create ", o.output});
            return 2;
        }
        output = std::move(*file);
    }

    const std::uint64_t repeat = o.repeat.value_or(1);
    std::size_t total = 0;
    for (std::uint32_t i = 0; i < p.count; ++i)
        total += selected(o, p.cases[i]) ? repeat : 0;
    if (s.saved.file)
        s.saved.records.reserve(total); // no allocation while cases run
    std::array<char, 49> brand;
    state.out = chosen->make();
    state.active_program = &p;
    const auto out = output ? output.get() : hoshino::win32::standard(hoshino::win32::stream::output);
    const run_info info{total, sink(out),
                        environment{hoshino::win32::processor_brand(brand), compiler_version(), clock(),
                                    o.cpu ? static_cast<std::int32_t>(*o.cpu) : -1, o.counters,
                                    allocations_tracked()}};
    int code = 0;
    if (!state.out.start(info)) {
        code = 2;
    } else {
        for (std::uint32_t i = 0; i < p.count; ++i)
            if (selected(o, p.cases[i]))
                for (std::uint64_t r = 0; r < repeat; ++r)
                    run_case(s, p.cases[i]);
        if (!state.out.finish(summary{state.measured, state.failed, state.regressions}))
            code = 2;
    }
    if (!close_baseline(s.saved)) {
        write_error({"--save-baseline: cannot write ", *o.save_baseline});
        code = 2;
    }
    if (code)
        return code;
    // 2 for infrastructure failures dominates 1 for a measured regression.
    return state.failed ? 2 : state.regressions ? 1 : 0;
}
}

extern "C" {
constinit thread_local std::size_t madi_fail_nothrow = 0;
constinit thread_local std::uint64_t madi_alloc_calls = 0, madi_free_calls = 0, madi_alloc_bytes = 0;
constinit bool madi_alloc_linked = false;
}
namespace madi::bench {
namespace {
std::uint64_t clock_now() noexcept {
    return detail::active_clock.source == clock_source::tsc ? detail::tsc_begin()
                                                            : static_cast<std::uint64_t>(detail::qpc_now());
}
// The closing read: rdtscp waits for the region's work to retire (tsc_begin's lfence; rdtsc
// would let it start early).
std::uint64_t clock_end() noexcept {
    return detail::active_clock.source == clock_source::tsc ? detail::tsc_end()
                                                            : static_cast<std::uint64_t>(detail::qpc_now());
}
}
bool allocations_tracked() noexcept { return madi_alloc_linked; }

result<void> scope::start() noexcept {
    if (running_)
        return std::unexpected(error::scope_running);
    auto profiling = hoshino::win32::start_dispatch_profiling();
    if (!profiling)
        return std::unexpected(error::counters_unavailable);
    auto cycles = hoshino::win32::thread_cycles();
    if (!cycles) {
        hoshino::win32::stop_dispatch_profiling(*profiling);
        return std::unexpected(error::counters_unavailable);
    }
    profiling_ = *profiling;
    cycles_ = *cycles;
    running_ = true;
    allocs_ = madi_alloc_calls;
    frees_ = madi_free_calls;
    bytes_ = madi_alloc_bytes;
    ticks_ = clock_now();
    return {};
}
scope::~scope() {
    if (running_) // an early return between start() and stop() still ends thread profiling
        hoshino::win32::stop_dispatch_profiling(profiling_);
}
result<counts> scope::stop() noexcept {
    const auto ticks = clock_end();
    const auto allocs = madi_alloc_calls;
    const auto frees = madi_free_calls;
    const auto bytes = madi_alloc_bytes;
    if (!running_)
        return std::unexpected(error::scope_not_running);
    running_ = false;
    auto cycles = hoshino::win32::thread_cycles();
    auto switches = hoshino::win32::context_switches(profiling_);
    hoshino::win32::stop_dispatch_profiling(profiling_);
    profiling_ = nullptr;
    if (!cycles || !switches)
        return std::unexpected(error::counters_unavailable);
    return counts{static_cast<double>(ticks - ticks_) * detail::active_clock.ns_per_tick,
                  *cycles - cycles_,
                  *switches,
                  allocs - allocs_,
                  frees - frees_,
                  bytes - bytes_,
                  madi_alloc_linked};
}
}

namespace madi::bench {
bool sink::write(std::string_view text) const noexcept { return hoshino::win32::write(handle_, text).has_value(); }

namespace {
constinit char console_storage[64 * 1024];
constinit text_buffer console_out{console_storage, sizeof console_storage};

void put_scaled(text_buffer &line, double value, std::string_view unit) noexcept {
    constexpr std::array<std::string_view, 5> prefixes{"", "k", "M", "G", "T"};
    std::size_t p = 0;
    while (value >= 1000.0 && p + 1 < prefixes.size())
        value /= 1000.0, ++p;
    line.put(value, p == 0 && value == static_cast<std::uint64_t>(value) ? 0 : value < 10 ? 2 : value < 100 ? 1 : 0);
    line.put(' ').put(prefixes[p]).put(unit);
}
constexpr std::string_view verdict_name(verdict v) noexcept {
    return hoshino::reflection::enum_name(v, "?");
}
}

bool console_reporter::flush() noexcept {
    if (!out_.write(console_out.view()))
        bad_ = true;
    console_out.clear();
    return !bad_;
}
bool console_reporter::start(const run_info &info) noexcept {
    out_ = info.out;
    const auto &env = info.env;
    char storage[512];
    text_buffer line(storage, sizeof storage);
    line.put("# ").put(env.processor.empty() ? std::string_view("unknown processor") : env.processor);
    line.put(" | ").put(env.compiler).put(" | ").put(env.clock.source == clock_source::tsc ? "tsc " : "qpc ");
    line.put(env.clock.frequency_hz / 1e9, 3).put(" GHz").put(env.clock.exact ? "" : " calibrated").put(" | cpu ");
    if (env.cpu < 0)
        line.put("any");
    else
        line.put(static_cast<std::uint64_t>(env.cpu));
    if (env.counters)
        line.put(env.allocations_tracked ? " | counters" : " | counters (allocations not tracked)");
    line.put('\n');
    console_out.put(line.view());
    return true;
}
static text_buffer &put_duration(text_buffer &line, double ns) noexcept {
    if (ns >= 1e9)
        return line.put(ns / 1e9, 3).put(" s/op");
    if (ns >= 1e6)
        return line.put(ns / 1e6, 3).put(" ms/op");
    if (ns >= 1e3)
        return line.put(ns / 1e3, 3).put(" us/op");
    return line.put(ns, 3).put(" ns/op");
}
static void put_work(text_buffer &line, const case_info &c) noexcept {
    if (c.items)
        line.put(c.items).put(" items/call  ");
    if (c.bytes)
        line.put(c.bytes).put(" bytes/call  ");
}
static void put_rates(text_buffer &line, const case_info &c, double ns) noexcept {
    if (!madi::bench::compare::valid_time(ns))
        return;
    if (c.items)
        put_scaled(line.put("  "), static_cast<double>(c.items) * 1e9 / ns, "items/s");
    if (c.bytes)
        put_scaled(line.put("  "), static_cast<double>(c.bytes) * 1e9 / ns, "B/s");
}
static text_buffer &put_timing(text_buffer &line, const sample &s) noexcept {
    put_duration(line.put("median "), s.ns_per_op);
    if (s.epochs > 1 && madi::bench::compare::valid_time(s.ns_per_op))
        line.put("  variation (MAD) ").put(100.0 * s.mad_ns_per_op / s.ns_per_op, 2).put('%');
    return line.put("  ").put(s.measured_iterations).put(" measured calls  ")
        .put(static_cast<std::uint64_t>(s.epochs)).put(s.epochs == 1 ? " epoch" : " epochs");
}
static void put_time_change(text_buffer &line, double ratio) noexcept {
    const madi::bench::compare::time_change change{ratio};
    if (!change.valid()) {
        line.put("comparison unavailable (invalid timing)");
        return;
    }
    if (change.unchanged())
        line.put("same time at displayed precision");
    else
        line.put(std::abs(change.percent()), 1).put("% ").put(change.direction()).put(" time");
    line.put(" (").put(change.rate(), 2).put("x baseline rate per call)");
}
static void put_signed_percent(text_buffer &line, double ratio) noexcept {
    const auto delta = madi::bench::compare::time_change{ratio}.percent();
    if (delta >= 0.0)
        line.put('+');
    line.put(delta, 1).put('%');
}
void console_reporter::line(const case_info &c, const sample &s, const pair_sample *pair,
                            const case_extras &x) noexcept {
    char storage[2048];
    text_buffer line(storage, sizeof storage);
    line.put(c.name).put("  ");
    put_work(line, c);
    put_timing(line, s);
    put_rates(line, c, s.ns_per_op);
    if (x.counters) {
        const auto &k = *x.counters;
        if (k.allocations_tracked) {
            line.put("  allocs ").put(k.allocations).put(" (");
            put_scaled(line, static_cast<double>(k.allocated_bytes), "B");
            line.put(")  frees ").put(k.frees);
        }
        line.put("  ctx ").put(k.context_switches).put("  ");
        put_scaled(line, static_cast<double>(k.thread_cycles), "cycles");
    }
    line.put('\n');
    if (pair) {
        line.put("#   Baseline ").put(c.baseline).put("  ");
        const auto *program = detail::state.active_program;
        const auto *base = program ? detail::find(*program, c.baseline) : nullptr;
        if (base)
            put_work(line, *base->info);
        put_timing(line, pair->baseline);
        if (base)
            put_rates(line, *base->info, pair->baseline.ns_per_op);
        line.put('\n');
        line.put("#   Paired time change: ");
        put_time_change(line, pair->ratio);
        if (s.epochs > 1 && madi::bench::compare::time_change{pair->ratio}.valid() &&
            madi::bench::compare::time_change{pair->ratio_ci_low}.valid() &&
            madi::bench::compare::time_change{pair->ratio_ci_high}.valid() &&
            pair->ratio_ci_low <= pair->ratio_ci_high) {
            line.put("  |  95% interval ");
            put_signed_percent(line, pair->ratio_ci_low);
            line.put(" to ");
            put_signed_percent(line, pair->ratio_ci_high);
            if (madi::bench::compare::includes_no_change(pair->ratio_ci_low, pair->ratio_ci_high))
                line.put(" (difference unclear)");
        }
        line.put('\n');
    }
    if (x.baseline) {
        if (x.baseline->outcome == verdict::missing) {
            line.put("#   Saved baseline missing for this case\n");
        } else {
            put_duration(line.put("#   Saved baseline "), x.baseline->baseline_ns).put("  |  ");
            put_time_change(line, x.baseline->ratio);
            line.put("  |  ").put(verdict_name(x.baseline->outcome)).put('\n');
        }
    }
    if (console_out.view().size() + line.view().size() > sizeof console_storage)
        flush();
    console_out.put(line.view());
}
void console_reporter::case_ended(const case_info &c, const sample &s, const case_extras &x) noexcept {
    line(c, s, nullptr, x);
}
void console_reporter::case_compared(const case_info &c, const pair_sample &p, const case_extras &x) noexcept {
    line(c, p.subject, &p, x);
}
void console_reporter::case_failed(const case_info &c, error e) noexcept {
    flush();
    detail::write_error({"benchmark failed: ", c.name, ": ", message(e)});
}
bool console_reporter::finish(const summary &s) noexcept {
    if (s.regressions) {
        char storage[128];
        text_buffer line(storage, sizeof storage);
        line.put("# ").put(s.regressions).put(" regression(s) against the baseline\n");
        console_out.put(line.view());
    }
    return flush();
}

namespace {
constinit char csv_storage[64 * 1024];
constinit text_buffer csv_out{csv_storage, sizeof csv_storage};

// RFC 4180 quoting only where needed: names may contain commas (args rows) or quotes.
void put_field(text_buffer &b, std::string_view s) noexcept {
    if (s.find_first_of(",\"\n") == std::string_view::npos) {
        b.put(s);
        return;
    }
    b.put('"');
    for (char ch : s)
        ch == '"' ? void(b.put("\"\"")) : void(b.put(ch));
    b.put('"');
}
template <class T> void put_field(text_buffer &b, T v) noexcept {
    if constexpr (std::same_as<T, double>) {
        // Round-trip CSV values. Rounding a confidence limit to 1 changes
        // the result of strict comparisons against zero time change.
        char digits[32];
        const auto [end, ec] = std::to_chars(digits, digits + sizeof digits, v);
        b.put(ec == std::errc{} ? std::string_view(digits, end) : "?");
    } else if constexpr (std::is_signed_v<T>)
        // Negate in unsigned arithmetic: -v overflows for the minimum value.
        v < 0 ? void(b.put("-").put(0ull - static_cast<std::uint64_t>(v))) : void(b.put(static_cast<std::uint64_t>(v)));
    else
        b.put(static_cast<std::uint64_t>(v));
}
csv_row make_row(const case_info &c, const sample &s, const pair_sample *pair, const case_extras &x) noexcept {
    csv_row r{};
    r.name = c.name;
    r.ns_per_op = s.ns_per_op, r.mad_ns_per_op = s.mad_ns_per_op, r.ci_low_ns = s.ci_low_ns;
    r.ci_high_ns = s.ci_high_ns, r.min_ns = s.min_ns, r.mean_ns = s.mean_ns, r.p05_ns = s.p05_ns;
    r.p95_ns = s.p95_ns, r.max_ns = s.max_ns;
    r.epochs = s.epochs, r.iterations_per_epoch = s.iterations_per_epoch;
    r.measured_iterations = s.measured_iterations, r.warmup_epochs = s.warmup_epochs;
    r.overhead_ns = s.overhead_ns, r.low_outliers = s.low_outliers, r.high_outliers = s.high_outliers;
    r.items_per_second = s.ns_per_op > 0 ? static_cast<double>(c.items) * 1e9 / s.ns_per_op : 0.0;
    r.bytes_per_second = s.ns_per_op > 0 ? static_cast<double>(c.bytes) * 1e9 / s.ns_per_op : 0.0;
    r.relative_to = pair ? std::string_view(c.baseline) : std::string_view();
    if (pair) {
        r.ratio = pair->ratio, r.ratio_ci_low = pair->ratio_ci_low, r.ratio_ci_high = pair->ratio_ci_high;
        r.paired_ns = pair->baseline.ns_per_op;
        r.paired_mad_ns = pair->baseline.mad_ns_per_op;
        r.paired_p95_ns = pair->baseline.p95_ns;
    }
    r.allocations = r.frees = r.allocated_bytes = r.context_switches = r.thread_cycles = -1;
    if (x.counters) {
        if (x.counters->allocations_tracked) {
            r.allocations = static_cast<std::int64_t>(x.counters->allocations);
            r.frees = static_cast<std::int64_t>(x.counters->frees);
            r.allocated_bytes = static_cast<std::int64_t>(x.counters->allocated_bytes);
        }
        r.context_switches = static_cast<std::int64_t>(x.counters->context_switches);
        r.thread_cycles = static_cast<std::int64_t>(x.counters->thread_cycles);
    }
    if (x.baseline) {
        r.baseline_ns = x.baseline->baseline_ns, r.baseline_ratio = x.baseline->ratio;
        r.verdict = verdict_name(x.baseline->outcome);
    }
    return r;
}
}

void csv_reporter::row(const csv_row &r) noexcept {
    char storage[2048];
    text_buffer line(storage, sizeof storage);
    bool first = true;
    template for (constexpr auto m : std::meta::nonstatic_data_members_of(^^csv_row, std::meta::access_context::unprivileged())) {
        if (!first)
            line.put(',');
        first = false;
        put_field(line, r.[:m:]);
    }
    line.put('\n');
    if (csv_out.view().size() + line.view().size() > sizeof csv_storage) {
        bad_ |= !out_.write(csv_out.view());
        csv_out.clear();
    }
    csv_out.put(line.view());
}
bool csv_reporter::start(const run_info &info) noexcept {
    out_ = info.out;
    csv_out.put("# ").put(info.env.processor).put(" | ").put(info.env.compiler).put('\n');
    bool first = true;
    template for (constexpr auto m : std::meta::nonstatic_data_members_of(^^csv_row, std::meta::access_context::unprivileged())) {
        if (!first)
            csv_out.put(',');
        first = false;
        csv_out.put(std::meta::identifier_of(m));
    }
    csv_out.put('\n');
    return true;
}
void csv_reporter::case_ended(const case_info &c, const sample &s, const case_extras &x) noexcept {
    row(make_row(c, s, nullptr, x));
}
void csv_reporter::case_compared(const case_info &c, const pair_sample &p, const case_extras &x) noexcept {
    row(make_row(c, p.subject, &p, x));
}
void csv_reporter::case_failed(const case_info &c, error e) noexcept {
    detail::write_error({"benchmark failed: ", c.name, ": ", message(e)});
}
bool csv_reporter::finish(const summary &) noexcept {
    bad_ |= !out_.write(csv_out.view());
    csv_out.clear();
    return !bad_;
}
}
