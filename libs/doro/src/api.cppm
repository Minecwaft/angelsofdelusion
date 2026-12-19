export module doro:api;
import std;
import hoshino;

export namespace doro {
struct severity {
    std::string_view macro, display;
    bool location;
    std::string_view alias;
    consteval severity(std::string_view m, std::string_view d, bool loc = false, std::string_view a = {})
        : macro(std::define_static_string(m)), display(std::define_static_string(d)), location(loc),
          alias(std::define_static_string(a)) {}
};
enum class level : unsigned char {
    trace [[=severity{"TRACE", "TRACE"}]],
    debug [[=severity{"DEBUG", "DEBUG"}]],
    info [[=severity{"LOG", "INFO"}]],
    warn [[=severity{"WARN", "WARN", true}]],
    // Windows headers define ERROR as a macro.
    error [[=severity{"ERROR", "ERROR", true, "error"}]],
    critical [[=severity{"CRITICAL", "CRITICAL", true}]],
    off
};
enum class clock_source : unsigned char { automatic, qpc };

using result = hoshino::result<void>;

struct [[=hoshino::interface_ref{"sink_ref"}]] sink_protocol {
    result write(std::span<const char> bytes) noexcept;
    result flush() noexcept;
};

using hoshino::bound;
struct options {
    [[=bound{1, 4096}]] std::size_t producer_slots = 32;
    [[=bound{32, std::uint64_t{1} << 30, true}]] std::size_t ring_bytes = 64 * 1024;
    bool console = true;
    std::filesystem::path file;
    [[=bound{0, std::to_underlying(level::off)}]] level threshold = level::info;
    [[=bound{1, 1u << 20}]] std::size_t drain_quota = 64;
    // INFINITE (0xFFFFFFFF) is reserved by the Win32 wait functions.
    [[=bound{0, 0xFFFFFFFE}]] std::chrono::milliseconds idle_wait{1};
    [[=bound{0, std::to_underlying(clock_source::qpc)}]] clock_source clock = clock_source::automatic;
    // An optional caller-owned sink that receives the same batches as console and file.
    sink_ref sink{};
};
using hoshino::invalid_option;
using hoshino::validate;

struct statistics {
    std::uint64_t accepted{}, written{}, queue_full{}, oversized{}, no_slot{}, output_errors{};
};
}

namespace doro::detail {
struct level_info {
    std::string_view display;
    bool location;
};
inline constexpr std::size_t level_count = std::to_underlying(level::off);
consteval std::array<level_info, level_count> make_level_table() {
    std::array<level_info, level_count> table{};
    template for (constexpr auto e : std::meta::enumerators_of(^^level)) {
        constexpr auto tag = std::meta::annotation_of<severity>(e);
        if constexpr (tag.has_value()) {
            constexpr auto s = *tag;
            table[std::to_underlying([:e:])] = {s.display, s.location};
        }
    }
    for (auto &entry : table)
        if (entry.display.empty())
            throw "every doro level below off needs a severity annotation";
    return table;
}
inline constexpr auto level_table = make_level_table();
static_assert(level_table[std::to_underlying(level::info)].display == "INFO");
static_assert(!level_table[std::to_underlying(level::info)].location &&
              level_table[std::to_underlying(level::warn)].location);
}
