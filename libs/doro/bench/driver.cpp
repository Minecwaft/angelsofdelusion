import std;
import doro_bench.adapter;

namespace {
using clock_type = std::chrono::steady_clock;
constexpr unsigned warmups = 65;
using bench::stamp, bench::timestamp;
double ns_per_tick() {
    auto start = clock_type::now();
    auto a = timestamp();
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    auto b = timestamp();
    return std::chrono::duration<double, std::nano>(clock_type::now() - start).count() / (b.tick - a.tick);
}
struct samples {
    std::vector<std::uint64_t> ticks, wake;
    std::uint64_t cold{};
    unsigned migrations{};
    std::uint64_t rejected{};
    std::vector<unsigned> migrated;
};
struct verification {
    std::uint64_t records{}, warm{};
    bool valid = true;
};
// Return the first byte after a canonical unsigned decimal (the logger's default format).
const char *decimal(const char *first, const char *end, unsigned &value) {
    auto parsed = std::from_chars(first, end, value);
    if (parsed.ec != std::errc{} || (parsed.ptr - first > 1 && *first == '0'))
        return nullptr;
    return parsed.ptr;
}
verification verify(const std::filesystem::path &path, unsigned producers, unsigned count) {
    verification v;
    std::vector<std::int64_t> last(producers, -1);
    auto *file = std::fopen(path.display_string().c_str(), "rb");
    if (!file) {
        v.valid = false;
        return v;
    }
    std::array<char, 65536> file_buffer;
    std::setvbuf(file, file_buffer.data(), bench::full_buffering, file_buffer.size());
    char buffer[1024];
    while (std::fgets(buffer, sizeof(buffer), file)) {
        std::string_view line = buffer;
        auto p = line.find("producer=");
        if (p == line.npos) {
            if (line.contains(" warm "))
                ++v.warm;
            else if (!line.starts_with("doro dropped "))
                v.valid = false;
            continue;
        }
        auto q = line.find(" sequence=", p);
        unsigned producer{}, seq{};
        const char *end = line.data() + line.size();
        auto number_end = q == line.npos ? nullptr : decimal(line.data() + q + 10, end, seq);
        if (!number_end || decimal(line.data() + p + 9, line.data() + q, producer) != line.data() + q ||
            producer >= producers || seq >= count || std::int64_t(seq) <= last[producer]) {
            v.valid = false;
            continue;
        }
        last[producer] = seq;
        std::string_view body(number_end, end);
        if (seq % 3 == 0) {
            unsigned value{};
            constexpr std::string_view key = " value=";
            bool valid = body.starts_with(key);
            if (valid) {
                auto value_end = decimal(number_end + key.size(), end, value);
                valid = value_end == end - 1 && *value_end == '\n' && value == seq * 3;
            }
            v.valid &= valid;
        } else if (seq % 3 == 1) {
            v.valid &= body.size() == 55 && body.starts_with(" text=") && body[6] == char('a' + seq % 26) &&
                       body.substr(7) == "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n";
        } else {
            constexpr std::string_view start = " position=Transform{x=1.5, y=2, z=";
            v.valid &= body.size() == start.size() + 3 && body.starts_with(start) &&
                       body[start.size()] == char('0' + seq % 8) && body.ends_with("}\n");
        }
        ++v.records;
    }
    v.valid = v.valid && !std::ferror(file);
    std::fclose(file);
    return v;
}
double percentile(const std::vector<std::uint64_t> &values, double p, double scale) {
    if (values.empty())
        return 0;
    const auto rank = static_cast<std::size_t>(std::ceil(p * values.size()));
    return values[rank - 1] * scale;
}
void usage(std::FILE *stream) {
    std::println(stream,
                 "Usage: doro_bench [--csv] PRODUCERS paced|saturated|disabled|sustained EVENTS_OR_TOTAL_RATE "
                 "[RING_KIB DRAIN_QUOTA IDLE_MS] [WINDOW_MS]");
    std::println(stream, "Example: doro_bench 1 paced 10000");
    std::println(stream, "sustained uses a total offered events/s and an optional window in ms (default 5000).");
}
int invalid_arguments() {
    usage(bench::errors());
    return 2;
}
}

int main(int argc, char **argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        usage(bench::output());
        return 0;
    }
    const bool csv = argc > 1 && std::string_view(argv[1]) == "--csv";
    if (csv) {
        --argc;
        ++argv;
    }
    if (argc != 4 && argc != 5 && argc != 7 && argc != 8)
        return invalid_arguments();
    unsigned producers{}, count{};
    auto number = [](const char *s, unsigned &v) {
        auto end = s + std::char_traits<char>::length(s);
        auto r = std::from_chars(s, end, v);
        return r.ec == std::errc{} && r.ptr == end;
    };
    const auto parsed = bench::parse<bench::workload>(argv[2]);
    if (!parsed || !number(argv[1], producers) || !number(argv[3], count) || !producers || producers > 32 || !count)
        return invalid_arguments();
    const auto mode = *parsed;
    const bool disabled = mode == bench::workload::disabled, paced = mode == bench::workload::paced,
               sustained = mode == bench::workload::sustained;
    const unsigned offered = sustained ? count : 0;
    unsigned window_ms = 5000;
    if ((argc == 5 || argc == 8) && (!sustained || !number(argv[argc - 1], window_ms) || !window_ms))
        return invalid_arguments();
    if (sustained) {
        auto n = std::uint64_t(offered) * window_ms / 1000 / producers;
        if (!n || n > std::numeric_limits<unsigned>::max())
            return invalid_arguments();
        count = static_cast<unsigned>(n);
    }
    const auto scale = ns_per_tick();
    bench::settings tuning;
    if (argc >= 7 && (!number(argv[4], tuning.ring_kib) || !number(argv[5], tuning.drain_quota) ||
                      !number(argv[6], tuning.idle_ms)))
        return invalid_arguments();
    auto path =
        std::filesystem::path(DORO_BENCH_DIR) /
        std::format("doro-bench-{}-{}.log", bench::library(), clock_type::now().time_since_epoch().count());
    const auto filename = path.display_string();
    const auto before_start = clock_type::now();
    if (std::filesystem::exists(path) || !bench::start(filename.c_str(), tuning))
        return 3;
    const auto startup_us =
        std::chrono::duration<double, std::micro>(clock_type::now() - before_start).count();
    double idle_cores = 0;
    if (disabled) {
        auto idle_start = clock_type::now();
        auto cpu = bench::process_cpu_ns();
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        idle_cores = (bench::process_cpu_ns() - cpu) /
                     std::chrono::duration<double, std::nano>(clock_type::now() - idle_start).count();
    }
    clock_type::time_point begin;
    std::latch ready(producers), go(1);
    std::vector<samples> measurements(producers);
    std::vector<std::thread> threads;
    std::atomic<bool> warm_ok{true};
    for (unsigned p = 0; p < producers; ++p)
        threads.emplace_back([&, p] {
            auto &m = measurements[p];
            const bool sample_all = disabled || paced;
            m.ticks.reserve(sample_all ? count : (std::size_t(count) + 7) / 8);
            if (paced)
                m.wake.reserve(count / 32);
            auto timer = sustained ? bench::make_timer() : nullptr;
            std::string text(48, 'a');
            const auto before = timestamp();
            bench::warm(p);
            const auto after = timestamp();
            if (before.cpu == after.cpu)
                m.cold = after.tick - before.tick;
            for (unsigned i = 1; i < warmups; ++i)
                bench::warm(p);
            if (!bench::flush())
                warm_ok.store(false);
            ready.count_down();
            go.wait();
            auto feed = [&]<bool CountDrops>() {
                for (unsigned seq = 0; seq < count; ++seq) {
                    if (CountDrops && seq % 16 == 0) {
                        const auto offset =
                            (std::uint64_t(seq) * producers + p * 16ull) * 1'000'000'000ull / offered;
                        const auto deadline = begin + std::chrono::nanoseconds(offset);
                        for (;;) {
                            auto left = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                            deadline - clock_type::now())
                                            .count();
                            if (left <= 0)
                                break;
                            if (timer && left > 150000)
                                bench::park_timer(timer, left - 50000);
                            else
                                __builtin_ia32_pause();
                        }
                    }
                    if (paced && seq && seq % 32 == 0)
                        std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    text.front() = static_cast<char>('a' + seq % 26);
                    bench::Transform position{1.5f, 2.0f, float(seq % 8)};
                    const bool sample = sample_all || seq % 8 == 0;
                    stamp a{};
                    if (sample)
                        a = timestamp();
                    bool admitted = true;
                    if constexpr (CountDrops)
                        admitted = bench::counted_event(p, seq, text, position);
                    else if (disabled)
                        bench::disabled(p, seq);
                    else
                        switch (seq % 3) {
                        case 0:
                            bench::scalar(p, seq);
                            break;
                        case 1:
                            bench::copied(p, seq, text);
                            break;
                        default:
                            bench::transform(p, seq, position);
                            break;
                        }
                    if (sample) {
                        auto b = timestamp();
                        if (a.cpu == b.cpu) {
                            m.ticks.push_back(b.tick - a.tick);
                            if (paced && seq && seq % 32 == 0)
                                m.wake.push_back(b.tick - a.tick);
                        } else {
                            ++m.migrations;
                            if (paced)
                                m.migrated.push_back(seq);
                        }
                    }
                    if constexpr (CountDrops)
                        m.rejected += !admitted;
                }
            };
            if (sustained)
                feed.template operator()<true>();
            else
                feed.template operator()<false>();
            bench::close_timer(timer);
        });
    ready.wait();
    begin = clock_type::now();
    go.count_down();
    for (auto &t : threads)
        t.join();
    const auto feed_seconds = std::chrono::duration<double>(clock_type::now() - begin).count();
    const bool stopped = bench::stop();
    const auto seconds = std::chrono::duration<double>(clock_type::now() - begin).count();
    auto verified = verify(path, producers, count);
    const auto attempts = std::uint64_t(producers) * count;
    const auto lost = disabled ? 0 : attempts - verified.records;
    std::uint64_t rejected = 0;
    for (const auto &m : measurements)
        rejected += m.rejected;
    const bool counted =
        bench::counts_match(verified.records, lost, verified.warm, sustained ? &rejected : nullptr);
    bool ok = warm_ok.load() && stopped && verified.valid && verified.warm == producers * warmups &&
              (!disabled || !verified.records) && (!paced || !lost) && counted;
    std::vector<std::uint64_t> all, cold, wake;
    unsigned migrations = 0;
    for (auto &m : measurements) {
        wake.insert(wake.end(), m.wake.begin(), m.wake.end());
        all.insert(all.end(), m.ticks.begin(), m.ticks.end());
        if (m.cold)
            cold.push_back(m.cold);
        migrations += m.migrations;
    }
    std::ranges::sort(all);
    std::ranges::sort(cold);
    std::ranges::sort(wake);
    auto cold_q = [&](double p) { return percentile(cold, p, scale); };
    auto warm_q = [&](double p) { return percentile(all, p, scale); };
    const bench::row result{.library = bench::library(),
                            .mode = bench::name_of(mode),
                            .producers = producers,
                            .attempts = attempts,
                            .cold_samples = cold.size(),
                            .cold_p50_ns = cold_q(.5),
                            .cold_p99_ns = cold_q(.99),
                            .cold_p999_ns = cold_q(.999),
                            .p50_ns = warm_q(.5),
                            .p99_ns = warm_q(.99),
                            .p999_ns = warm_q(.999),
                            .written = verified.records,
                            .dropped = lost,
                            .records_per_sec = verified.records / seconds,
                            .migrations = migrations,
                            .ns_per_tick = scale,
                            .status = ok ? "ok" : "failed",
                            .offered = offered,
                            .feed_seconds = feed_seconds,
                            .startup_us = startup_us,
                            .idle_cores = idle_cores,
                            .wake_p50_ns = percentile(wake, .5, scale),
                            .wake_p99_ns = percentile(wake, .99, scale),
                            .clock = bench::clock_name()};
    if (csv) {
        bench::print_csv(result);
    } else {
        std::println("{}_bench / {}  |  {} producer threads  |  {} attempted events", result.library, result.mode,
                     result.producers, result.attempts);
        if (!all.empty())
            std::println("Producer latency  median {:.2f} ns  |  p99 {:.2f} ns  |  {} samples",
                         result.p50_ns, result.p99_ns, all.size());
        else
            std::println("Producer latency unavailable (no samples)");
        if (!cold.empty())
            std::println("First-call latency  median {:.2f} ns  |  {} samples", result.cold_p50_ns, result.cold_samples);
        std::println("Sink  {:.0f} records/s  |  {} written  |  {} dropped  |  {:.3f} s total",
                     result.records_per_sec, result.written, result.dropped, seconds);
        if (sustained)
            std::println("Offered load  {} events/s  |  {:.3f} s feeding", result.offered, result.feed_seconds);
        if (!wake.empty())
            std::println("Wake latency  median {:.2f} ns  |  p99 {:.2f} ns", result.wake_p50_ns, result.wake_p99_ns);
        if (disabled)
            std::println("Idle writer CPU  {:.4f} cores", result.idle_cores);
        std::println("Startup {:.2f} us  |  sink clock {}  |  {} producer migrations  |  verification {}",
                     result.startup_us, result.clock, result.migrations, result.status);
    }
    if (paced && std::getenv("DORO_BENCH_PROFILE")) {
        std::array<std::array<std::vector<std::uint64_t>, 3>, 4> bins;
        for (auto &m : measurements) {
            std::size_t idx = 0, miss = 0;
            for (unsigned seq = 0; seq < count; ++seq) {
                if (miss < m.migrated.size() && m.migrated[miss] == seq) {
                    ++miss;
                    continue;
                }
                auto pos = seq % 32;
                bins[pos < 3 ? pos : 3][seq % 3].push_back(m.ticks[idx++]);
            }
        }
        for (std::size_t pos = 0; pos < bins.size(); ++pos)
            for (std::size_t shape = 0; shape < 3; ++shape) {
                auto &v = bins[pos][shape];
                std::ranges::sort(v);
                std::println(bench::errors(), "position {}, shape {}, p50 {:.0f}, p99 {:.0f}, above 150 ns {}/{}", pos, shape,
                             percentile(v, .5, scale), percentile(v, .99, scale),
                             v.end() - std::upper_bound(v.begin(), v.end(), 150 / scale), v.size());
            }
    }
    if (ok)
        std::filesystem::remove(path);
    else
        std::println(
            bench::errors(), "verification failed (payload {}, warm {}/{}, counts {}, stopped {}); retained output {}",
            verified.valid, verified.warm, producers * warmups, counted, stopped, filename);
    return ok ? 0 : 4;
}
