export module doro.test;
import doro;
import hoshino;
import madi;

extern "C++" {
void begin_allocations() noexcept;
unsigned end_allocations() noexcept;
int break_stderr();
void restore_stderr(int);
void log_with_windows_headers();
std::uintptr_t narrow_test_affinity();
void restore_test_affinity(std::uintptr_t);
void log_guarded_strings();
}

namespace doro_tests {
// Each case gets its own scratch directory, removed when the case ends. (doro_check shared one
// directory across the run and kept it after a failure.)
struct context {
    std::filesystem::path dir;
    context() {
        static unsigned next = 0;
        dir = std::filesystem::temp_directory_path() /
              std::format("doro-test-{}-{}", std::chrono::steady_clock::now().time_since_epoch().count(), next++);
        std::filesystem::create_directory(dir);
    }
    context(const context &) = delete;
    ~context() {
        std::error_code ignored;
        std::filesystem::remove_all(dir, ignored);
    }
};
std::string read(const std::filesystem::path &path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
struct memory_sink {
    std::string bytes;
    unsigned flushes = 0;
    doro::result write(std::span<const char> b) noexcept {
        bytes.append(b.data(), b.size());
        return {};
    }
    doro::result flush() noexcept {
        ++flushes;
        return {};
    }
};
enum class Mode { idle, running };
struct Position {
    float x, y;
};
struct Base {
    int tag;
};
struct Event : Base {
    Position position;
    Mode mode;
    std::array<int, 2> bounds;
    std::string_view name;
};
struct Limits {
    [[=doro::bound{2, 9}]] int depth = 3;
    [[=doro::bound{8, 64, true}]] unsigned width = 16;
    int untagged = -1;
};
static_assert(doro::validate(Limits{}));
static_assert(doro::validate(Limits{.depth = 10}).error().field == "depth");
static_assert(doro::validate(Limits{.width = 24}).error().field == "width");
enum class Alarm : std::uint8_t {
    quiet [[=hoshino::trace_info{hoshino::trace_level::debug, "all quiet"}]],
    fire [[=hoshino::trace_info{hoshino::trace_level::warning, "the pool caught fire"}]],
};
struct AlarmEvent {
    Alarm kind;
    std::uint32_t room;
};
constexpr std::uint64_t header_bytes = 8;
}

export namespace doro_tests {
[[=madi::Suite{"doro", "options"}]] void options(context &) {
    madi::EXPECT!(doro::validate(doro::options{.ring_bytes = 33}).error().field == "ring_bytes");
    madi::EXPECT!(doro::validate(doro::options{.producer_slots = 0}).error().field == "producer_slots");
    madi::EXPECT!(doro::validate(doro::options{.threshold = static_cast<doro::level>(9)}).error().field == "threshold");
    madi::EXPECT!(doro::validate(doro::options{.idle_wait = std::chrono::milliseconds(-1)}).error().field == "idle_wait");
    madi::EXPECT!(doro::validate(doro::options{}).has_value());
    madi::EXPECT!(!doro::start({.ring_bytes = 33}));
    madi::EXPECT!(!doro::start({.console = false}));
}
[[=madi::Suite{"doro", "api"}]] void api(context &ctx) {
    auto file = ctx.dir / "api.log";
    madi::EXPECT!(!doro::start({.console = false, .file = ctx.dir / "absent" / "x"}));
    madi::EXPECT!(doro::start({.ring_bytes = 262144, .console = false, .file = file}).has_value());
    madi::EXPECT!(!doro::start());
    int calls = 0;
    doro::DEBUG!(++calls);
    madi::EXPECT!(calls == 0);
    doro::set_level(doro::level::trace);
    doro::LOGF!("order {} {}", ++calls, ++calls);
    doro::LOGF!("temporary {}", std::string_view(std::string(255, 'v')));
    doro::LOGF!("precise {:.2f} {{}}", 1.25);
    std::string name = "before";
    Event event{{9}, {1.5f, 2}, Mode::running, {2, 8}, name};
    doro::LOG!(event);
    doro::LOG!("mark", name);
    name.assign("after!");
    char raw[3] = {'a', 'b', 'c'};
    doro::LOGF!("chars {}", raw);
    char padded[8] = "abc";
    padded[7] = 'z';
    std::u8string u8text = u8"café";
    auto u8view = std::u8string_view(u8text);
    doro::LOG!(u8"UTF-8", u8view);
    char left[2] = "L", right[2] = "R";
    doro::LOG!(("?"[0] ? left : right));
    doro::LOG!((R"(joined raw)" " text"));
    doro::LOGF!("padded '{}' nul '{}' enum {}", padded, std::string_view("x\0y", 3), static_cast<Mode>(17));
    log_with_windows_headers();
    doro::WARN!("warning");
    std::string large(91000, 'q');
    large.replace(65530, 4, "\xf0\x9f\x8c\x99");
    doro::LOGF!("large {}", large);
    std::string_view utf = "caf\xc3\xa9";
    begin_allocations();
    doro::LOG!(utf);
    madi::EXPECT!(end_allocations() == 0u);
    unsigned cold_alloc = ~0u;
    std::thread fresh([&] {
        begin_allocations();
        doro::LOG!("fresh", utf);
        cold_alloc = end_allocations();
    });
    fresh.join();
    madi::EXPECT!(cold_alloc == 0u);
    madi::EXPECT!(doro::flush().has_value());
    auto live = doro::stats();
    auto bytes = read(file);
    madi::EXPECT!(live.accepted == static_cast<std::uint64_t>(std::ranges::count(bytes, '\n')));
    madi::EXPECT!(live.written == live.accepted);
    madi::EXPECT!(calls == 2 && bytes.contains("order 1 2"));
    madi::EXPECT!(bytes.contains("temporary " + std::string(255, 'v')));
    madi::EXPECT!(bytes.contains("precise 1.25 {}"));
    madi::EXPECT!(bytes.contains("position=Position{x=1.5, y=2}, mode=running, bounds=[2, 8], name=before"));
    madi::EXPECT!(bytes.contains("tag=9") && bytes.contains("mark name=before"));
    madi::EXPECT!(bytes.contains("chars abc") && bytes.contains("suites.cppm:") && bytes.contains("warning"));
    madi::EXPECT!(bytes.contains("UTF-8 u8view=caf\xc3\xa9"));
    madi::EXPECT!(bytes.contains("=L\n") && bytes.contains("] joined raw text\n"));
    std::string embedded = "padded 'abc' nul 'x";
    embedded.push_back('\0');
    madi::EXPECT!(bytes.contains(embedded + "y' enum 17"));
    madi::EXPECT!(bytes.contains("ERROR") && bytes.contains("Win32 error") && bytes.contains("Win32 formatted 17"));
    madi::EXPECT!(bytes.contains("INFO [t") && !bytes.contains("LOG [t"));
    madi::EXPECT!(bytes.contains("large " + large + "\n"));
    madi::EXPECT!(doro::stop().has_value());
    const auto stats = doro::stats();
    madi::EXPECT!(stats.accepted == live.accepted && stats.accepted == stats.written && !stats.output_errors &&
           !stats.queue_full);
    doro::LOG!(++calls);
    madi::EXPECT!(calls == 2);
}
[[=madi::Suite{"doro", "constant folding"}]] void constant_folding(context &) {
    memory_sink memory;
    madi::EXPECT!(doro::start({.console = false, .sink = doro::sink_ref::bind(memory)}).has_value());
    constexpr int players = 4;
    int frame = 7;
    doro::LOG!("lobby", players, Mode::running, true, frame);
    const auto before = doro::testing::published();
    doro::LOG!("folded", players, 12u, Mode::idle);
    // A call whose arguments are all constants publishes only its header.
    madi::EXPECT!(doro::testing::published() - before == header_bytes);
    madi::EXPECT!(doro::stop().has_value());
    madi::EXPECT!(memory.bytes.contains("lobby players=4 Mode::running=running true=true frame=7\n"));
    madi::EXPECT!(memory.bytes.contains("folded players=4 12u=12 Mode::idle=idle\n"));
    madi::EXPECT!(memory.flushes >= 1);
}
[[=madi::Suite{"doro", "trace adapter"}]] void trace_adapter(context &) {
    memory_sink memory;
    madi::EXPECT!(doro::start({.console = false, .sink = doro::sink_ref::bind(memory)}).has_value());
    const auto trace = doro::trace<AlarmEvent>(); // compiles only if the sink passes bind()'s proof
    madi::EXPECT!(static_cast<bool>(trace));
    trace.on_trace({Alarm::fire, 12});
    trace.on_trace({Alarm::quiet, 3}); // debug: below the default level
    doro::log_stats("room", AlarmEvent{Alarm::quiet, 4});
    madi::EXPECT!(doro::stop().has_value());
    madi::EXPECT!(memory.bytes.contains("WARN") && memory.bytes.contains("the pool caught fire"));
    madi::EXPECT!(memory.bytes.contains("kind=fire, room=12"));
    madi::EXPECT!(!memory.bytes.contains("all quiet"));
    madi::EXPECT!(memory.bytes.contains("room") && memory.bytes.contains("room=4"));
}
[[=madi::Suite{"doro", "sink protocol"}]] void sink_protocol(context &ctx) {
    memory_sink memory;
    auto file = ctx.dir / "sinks.log";
    madi::EXPECT!(doro::start({.console = false, .file = file, .sink = doro::sink_ref::bind(memory)}).has_value());
    doro::LOGF!("to both {}", 1);
    madi::EXPECT!(doro::stop().has_value());
    madi::EXPECT!(memory.bytes.contains("to both 1\n"));
    madi::EXPECT!(memory.bytes == read(file));
}
[[=madi::Suite{"doro", "compiled fields"}]] void compiled_fields(context &ctx) {
    auto file = ctx.dir / "format.log";
    madi::EXPECT!(doro::start({.ring_bytes = 262144, .console = false, .file = file, .clock = doro::clock_source::qpc})
               .has_value());
    madi::EXPECT!(doro::testing::clock() == doro::testing::clock_kind::qpc);
    double number = -18.375;
    int width = 11, precision = 3;
    std::string_view word = "caf\xc3\xa9";
    auto expected = std::format("{2:^9} {0:+0{1}.{3}f} {{x}} {0:g}", number, width, word, precision);
    doro::LOGF!("{2:^9} {0:+0{1}.{3}f} {{x}} {0:g}", number, width, word, precision);
    doro::LOGF!("auto={:{}.{}f} next={:x}", number, width, precision, 255);
    doro::LOGF!("{{esc}}");
    int long_width = 70000;
    doro::LOGF!("padding[{:>{}}] end", "long", long_width);
    std::array<std::string_view, 40> many;
    many.fill(word);
    doro::LOG!(many);
    std::array<double, 8> floats{0.0,
                                 -0.0,
                                 1e-100,
                                 1e+100,
                                 123456789.0,
                                 std::numeric_limits<double>::infinity(),
                                 -std::numeric_limits<double>::infinity(),
                                 std::numeric_limits<double>::quiet_NaN()};
    for (auto x : floats)
        doro::LOGF!("default {}", x);
    log_guarded_strings();
    madi::EXPECT!(doro::stop().has_value());
    auto bytes = read(file);
    madi::EXPECT!(bytes.contains(expected));
    madi::EXPECT!(bytes.contains(std::format("auto={:{}.{}f} next={:x}", number, width, precision, 255)));
    madi::EXPECT!(bytes.contains("{esc}\n"));
    madi::EXPECT!(bytes.contains("padding[" + std::string(long_width - 4, ' ') + "long] end\n"));
    std::string list = "many=[";
    for (unsigned i = 0; i < many.size(); ++i) {
        if (i)
            list += ", ";
        list += word;
    }
    madi::EXPECT!(bytes.contains(list + "]"));
    for (auto x : floats)
        madi::EXPECT!(bytes.contains(std::format("default {}\n", x)));
    unsigned guarded = 0;
    for (unsigned i = 0; i <= 257; ++i)
        guarded += bytes.contains(std::format("guard {} {}\n", i, std::string(i, 'g')));
    madi::EXPECT!(guarded == 258u);
}
[[=madi::Suite{"doro", "writer render"}]] void writer_render(context &) {
    char buffer[128];
    for (unsigned i = 0; i < 128; ++i) {
        float value = (static_cast<int>(i) - 63) * 0.125f;
        auto rendered = doro::testing::render<"frame={0:08x} ms={1:+09.3f}">(buffer, i, value);
        const auto expected = std::format("frame={0:08x} ms={1:+09.3f}", i, value);
        madi::EXPECT!(rendered == expected);
        if (rendered != expected)
            break; // one report is enough
    }
    madi::EXPECT!(doro::testing::render<"{} and {}">(buffer, 3, Mode::idle) == std::string_view("3 and idle"));
}
struct timed {
    std::uint32_t frame;
    std::chrono::microseconds took;
};
[[=madi::Suite{"doro", "durations"}]] void durations(context &) {
    using namespace std::chrono_literals;
    char buffer[128];
    madi::EXPECT!(doro::testing::render<"{}">(buffer, 16ms) == std::string_view("16ms"));
    madi::EXPECT!(doro::testing::render<"{}">(buffer, 250us) == std::format("{}", 250us));
    madi::EXPECT!(doro::testing::render<"{}">(buffer, 3min) == std::string_view("3min"));
    madi::EXPECT!(doro::testing::render<"{}">(buffer, std::chrono::duration<float, std::milli>{16.5f}) ==
                  std::string_view("16.5ms"));
    madi::EXPECT!(doro::testing::render<"{}">(buffer, std::chrono::duration<int, std::ratio<1, 60>>{2}) ==
                  std::string_view("2[1/60]s"));
    madi::EXPECT!(doro::testing::render<"{:%Q}">(buffer, 1500ns) == std::string_view("1500"));
    madi::EXPECT!(doro::testing::render<"{}">(buffer, timed{7, 40us}) == std::format("timed{{frame=7, took={}}}", 40us));
}
[[=madi::Suite{"doro", "header at ring end"}]] void header_at_ring_end(context &ctx) {
    for (auto clock : {doro::clock_source::automatic, doro::clock_source::qpc}) {
        auto file = ctx.dir / (clock == doro::clock_source::qpc ? "wrap-qpc.log" : "wrap-auto.log");
        madi::EXPECT!(doro::start({.producer_slots = 1, .console = false, .file = file, .clock = clock}).has_value());
        std::string fill(65536 - 8 - header_bytes - 2 * sizeof(std::size_t), 'a');
        doro::LOGF!("{}", fill);
        madi::EXPECT!(doro::flush().has_value());
        doro::LOGF!("wrapped {} {}", 42, std::string_view("payload"));
        madi::EXPECT!(doro::stop().has_value());
        auto result = doro::stats();
        madi::EXPECT!(result.written == 2 && result.accepted == 2 && !result.queue_full);
        madi::EXPECT!(read(file).contains("wrapped 42 payload\n"));
    }
}
[[=madi::Suite{"doro", "backlog boundaries"}]] void backlog_boundaries(context &ctx) {
    constexpr std::size_t wake = 16384;
    constexpr auto overhead = header_bytes + 2 * sizeof(std::size_t); // header, length, view length
    for (auto capacity : {wake / 2, wake * 4}) {
        auto file = ctx.dir / std::format("backlog-{}.log", capacity);
        auto started = doro::start({.producer_slots = 1, .ring_bytes = capacity, .console = false, .file = file,
                                    .idle_wait = std::chrono::seconds(30)});
        madi::REQUIRE!(started.has_value());
        std::uint64_t expected = 0;
        unsigned records = 0;
        // Reuse the same slot with nonzero byte cursors on a second thread.
        for (unsigned owner = 0; owner != 2; ++owner) {
            std::thread producer([&] {
                for (auto bytes : {wake, wake - 8, std::size_t{64}, 2 * wake + 8}) {
                    if (capacity < wake)
                        bytes = capacity / 2;
                    std::string value(bytes - overhead, 'x');
                    doro::LOGF!("{}", std::string_view(value));
                    expected += bytes;
                    ++records;
                    madi::REQUIRE!(doro::testing::published() == expected); // leaves the producer lambda
                    if (bytes < wake) {
                        madi::EXPECT!(doro::flush().has_value());
                        continue;
                    }
                    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                    while (doro::testing::consumed() != expected && std::chrono::steady_clock::now() < deadline)
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    madi::EXPECT!(doro::testing::consumed() == expected);
                }
            });
            producer.join();
            madi::EXPECT!(doro::flush().has_value());
        }
        madi::EXPECT!(doro::stop().has_value());
        auto s = doro::stats();
        madi::EXPECT!(s.written == records && s.accepted == records && !s.queue_full && !s.no_slot && !s.oversized);
    }
}
[[=madi::Suite{"doro", "clock transition"}]] void clock_transition(context &ctx) {
    using doro::testing::clock_kind;
    auto path = ctx.dir / "clock.log";
    madi::EXPECT!(doro::start({.console = false, .file = path}).has_value());
    doro::LOG!("before clock change");
    // Without an exact KUSER_SHARED_DATA mapping the session starts on QPC and the writer
    // upgrades it after a 12 ms background calibration.
    auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (doro::testing::clock() == clock_kind::qpc && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    madi::EXPECT!(doro::testing::clock() == clock_kind::tsc_mapped);
    doro::LOG!("after upgrade");
    if (auto mask = narrow_test_affinity()) {
        until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (doro::testing::clock() != clock_kind::qpc && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        madi::EXPECT!(doro::testing::clock() == clock_kind::qpc);
        restore_test_affinity(mask);
    }
    doro::LOG!("after clock change");
    madi::EXPECT!(doro::stop().has_value());
    auto data = read(path);
    double previous = -1;
    unsigned lines = 0;
    for (auto line : data | std::views::split('\n')) {
        std::string_view text(line.begin(), line.end());
        if (text.empty())
            continue;
        double ms = -1;
        std::from_chars(text.data() + 1, text.data() + text.size(), ms);
        madi::EXPECT!(ms >= previous && ms < 5000);
        previous = ms;
        ++lines;
    }
    madi::EXPECT!(lines == 3u);
}
[[=madi::Suite{"doro", "stamp rebase"}]] void stamp_rebase(context &ctx) {
    for (auto clock : {doro::clock_source::automatic, doro::clock_source::qpc}) {
        auto path = ctx.dir / (clock == doro::clock_source::qpc ? "stamp-qpc.log" : "stamp-auto.log");
        madi::REQUIRE!(
            doro::start({.console = false, .file = path, .idle_wait = std::chrono::seconds(30), .clock = clock})
                .has_value());
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        doro::LOG!("first");
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        doro::LOG!("second");
        madi::EXPECT!(doro::stop().has_value());
        std::vector<double> stamps;
        for (auto line : read(path) | std::views::split('\n')) {
            std::string_view text(line.begin(), line.end());
            double ms = -1;
            if (!text.empty() && std::from_chars(text.data() + 1, text.data() + text.size(), ms).ec == std::errc{})
                stamps.push_back(ms);
        }
        madi::EXPECT!(stamps.size() == 2u);
        if (stamps.size() != 2u)
            continue;
        madi::EXPECT!(stamps[0] >= 0 && stamps[0] < 5000);
        madi::EXPECT!(stamps[1] - stamps[0] >= 49 && stamps[1] - stamps[0] < 5000);
    }
}
[[=madi::Suite{"doro", "wrap and slots"}]] void wrap_and_slots(context &ctx) {
    auto file = ctx.dir / "wrap.log";
    madi::EXPECT!(doro::start({.producer_slots = 1,
                        .ring_bytes = 128,
                        .console = false,
                        .file = file,
                        .idle_wait = std::chrono::minutes(5)})
               .has_value());
    std::string text(53, 'x');
    for (int i = 0; i < 70; ++i) {
        doro::LOGF!("rec {} {}", i, text);
        madi::EXPECT!(doro::flush().has_value());
    }
    std::string large(130, 'y');
    doro::LOG!(large);
    std::thread extra([] { doro::ERROR!("no slot"); });
    extra.join();
    for (int i = 0; i < 40000; ++i)
        doro::LOGF!("burst {}", i);
    madi::EXPECT!(doro::stop().has_value());
    auto stats = doro::stats();
    madi::EXPECT!(stats.oversized == 1 && stats.no_slot == 1 && stats.queue_full != 0);
    madi::EXPECT!(stats.accepted + stats.queue_full == 40070 && stats.written == stats.accepted);
    auto bytes = read(file);
    std::size_t cursor = 0;
    bool ordered = true;
    for (int i = 0; i < 70 && ordered; ++i) {
        auto expected = std::format("rec {} {}\n", i, text);
        auto pos = bytes.find(expected, cursor);
        ordered = pos != bytes.npos;
        cursor = pos + expected.size();
    }
    madi::EXPECT!(ordered);
    madi::EXPECT!(bytes.contains("doro dropped"));
    madi::EXPECT!(doro::start({.producer_slots = 1, .console = false, .file = file}).has_value());
    for (int i = 0; i < 16; ++i) {
        std::thread t([&] { doro::LOGF!("recycled {}", i); });
        t.join();
        madi::EXPECT!(doro::flush().has_value());
    }
    madi::EXPECT!(doro::stop().has_value());
    madi::EXPECT!(doro::stats().accepted == 16u);
}
[[=madi::Suite{"doro", "ticket reuse"}]] void ticket_reuse(context &ctx) {
    // More threads than tickets forces recycling after thread exit.
    madi::EXPECT!(doro::start({.producer_slots = 1, .console = false, .file = ctx.dir / "tickets.log"}).has_value());
    constexpr unsigned batch = 64, threads = 1032 * batch;
    unsigned logged = 0;
    std::vector<std::thread> live;
    live.reserve(batch);
    for (unsigned first = 0; first < threads; first += batch) {
        for (unsigned i = first; i < first + batch; ++i)
            live.emplace_back([i] {
                if (i % batch == 0)
                    doro::LOGF!("ticket {}", i);
            });
        for (auto &t : live)
            t.join();
        live.clear();
        ++logged;
        madi::EXPECT!(doro::flush().has_value());
    }
    madi::EXPECT!(doro::stop().has_value());
    auto stats = doro::stats();
    madi::EXPECT!(stats.accepted == logged);
    madi::EXPECT!(stats.no_slot == 0u);
}
[[=madi::Suite{"doro", "concurrent"}]] void concurrent(context &ctx) {
    madi::EXPECT!(doro::start({.console = false, .file = ctx.dir / "concurrent.log"}).has_value());
    std::atomic<bool> running{true};
    std::barrier ready{9};
    std::vector<std::thread> producers;
    for (int t = 0; t < 8; ++t)
        producers.emplace_back([&, t] {
            int serial = 0;
            doro::LOGF!("start {}", t);
            ready.arrive_and_wait();
            while (running.load(std::memory_order_relaxed)) {
                doro::LOGF!("thread {} {}", t, serial);
                ++serial;
            }
        });
    ready.arrive_and_wait();
    for (int i = 0; i < 3; ++i)
        madi::EXPECT!(doro::flush().has_value());
    madi::EXPECT!(doro::stop().has_value());
    auto s = doro::stats();
    madi::EXPECT!(s.accepted >= 8 && s.accepted == s.written);
    madi::EXPECT!(doro::start({.console = false, .file = ctx.dir / "restart.log"}).has_value());
    running.store(false);
    for (auto &t : producers)
        t.join();
    madi::EXPECT!(doro::stop().has_value());
}
[[=madi::Suite{"doro", "shutdown and exit"}]] void shutdown_and_exit(context &ctx) {
    // Keep some TLS owners alive across sessions while others disappear during shutdown.
    for (unsigned trial = 0; trial < 12; ++trial) {
        auto options = doro::options{
            .producer_slots = 8, .console = false, .file = ctx.dir / "detach.log", .clock = doro::clock_source::qpc};
        madi::EXPECT!(doro::start(options).has_value());
        std::barrier ready{9};
        std::latch restarted(1);
        std::vector<std::thread> threads;
        for (unsigned n = 0; n < 8; ++n)
            threads.emplace_back([&, n] {
                doro::LOGF!("owner {}", n);
                ready.arrive_and_wait();
                for (unsigned i = 0; i < 256; ++i)
                    doro::LOGF!("before {} {}", n, i);
                if (n % 2 == 0) {
                    restarted.wait();
                    doro::LOGF!("after {}", n);
                }
            });
        ready.arrive_and_wait();
        madi::EXPECT!(doro::stop().has_value());
        auto stats = doro::stats();
        madi::EXPECT!(stats.accepted >= 8 && stats.accepted == stats.written);
        madi::EXPECT!(doro::start(options).has_value());
        restarted.count_down();
        for (auto &thread : threads)
            thread.join();
        madi::EXPECT!(doro::stop().has_value());
        stats = doro::stats();
        madi::EXPECT!(stats.accepted >= 4 && stats.accepted == stats.written);
    }
}
[[=madi::Suite{"doro", "sink failure"}]] void sink_failure(context &ctx) {
    int saved = break_stderr();
    madi::REQUIRE!(saved >= 0);
    auto file = ctx.dir / "healthy.log";
    madi::EXPECT!(doro::start({.file = file}).has_value());
    doro::ERROR!("first");
    madi::EXPECT!(!doro::flush());
    doro::LOG!("second");
    madi::EXPECT!(!doro::stop());
    restore_stderr(saved);
    madi::EXPECT!(doro::stats().output_errors != 0);
    madi::EXPECT!(read(file).contains("second"));
}
[[=madi::Suite{"doro", "format failure"}]] void format_failure(context &ctx) {
    auto file = ctx.dir / "format-error.log";
    madi::EXPECT!(doro::start({.console = false, .file = file}).has_value());
    int width = -3;
    doro::LOGF!("{:{}}", 7, width);
    doro::LOG!("after format failure");
    auto flushed = doro::flush();
    auto stopped = doro::stop();
    madi::EXPECT!(!flushed && !stopped);
    auto bytes = read(file);
    madi::EXPECT!(doro::stats().output_errors == 1u);
    madi::EXPECT!(bytes.contains("[doro format error]") && bytes.contains("after format failure"));
}
}
