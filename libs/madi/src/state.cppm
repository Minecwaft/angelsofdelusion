module madi:state;
import hoshino;
import std;
import :api;
import :report;
import :value;
import :expect;
import :discover;


namespace madi::detail {
// Shared between a supervising parent and one child process. The child writes; the parent
// reads after the child exits or while it enforces a timeout.
struct alignas(64) child_page {
    std::atomic<std::uint64_t> position; // 1 + order position of the running case, 0 before the first
    std::atomic<std::uint64_t> finished; // positions completed
    std::atomic<std::uint32_t> case_index;
    std::atomic<std::uint32_t> timeout_ms;
    std::atomic<std::uint64_t> started; // QPC at the running case's start
    std::atomic<std::uint64_t> passed, failed, assertions, exceptions, dropped;
    std::atomic<std::uint32_t> done;    // the child completed its sequence
    void clear() noexcept {
        for (auto *a : {&position, &finished, &started, &passed, &failed, &assertions, &exceptions, &dropped})
            a->store(0, std::memory_order_relaxed);
        case_index.store(0, std::memory_order_relaxed);
        timeout_ms.store(0, std::memory_order_relaxed);
        done.store(0, std::memory_order_release);
    }
};

using page_view = hoshino::win32::mapped_view<child_page>;
using child_mapping = hoshino::win32::shared_memory<child_page>;
// The workspace's one QPC reader (hoshino::clock), unsigned for madi's elapsed-time arithmetic.
inline std::uint64_t qpc() noexcept { return static_cast<std::uint64_t>(hoshino::clock::qpc()); }
inline std::uint64_t qpc_frequency() noexcept { return static_cast<std::uint64_t>(hoshino::clock::qpc_frequency()); }
inline std::uint64_t qpc_to_ns(std::uint64_t ticks) noexcept {
    static const std::uint64_t frequency = qpc_frequency();
    return hoshino::clock::ticks_to_ns(ticks, frequency);
}

inline std::wstring widen(std::string_view text) {
    return hoshino::win32::widen_utf8(text).value_or(std::wstring{});
}

enum class isolation : unsigned char { off, crash, each };
struct shard_spec {
    std::uint32_t index, count;
};
inline bool parse_option(std::string_view text, shard_spec &out) {
    auto slash = text.find('/');
    return slash != text.npos && hoshino::cli::parse_value(text.substr(0, slash), out.index) &&
           hoshino::cli::parse_value(text.substr(slash + 1), out.count) && out.index < out.count;
}
// One annotation per command-line option; the parser in runtime.cpp is generated from them.
using hoshino::cli::flag;
struct options {
    [[=flag{"--help", "", "print this text"}]] bool help = false;
    [[=flag{"--verbose"}]] bool verbose = false;
    [[=flag{"--list"}]] bool list = false;
    [[=flag{"--filter", "PATTERN", ""}]] std::vector<std::string_view> filter{};
    [[=flag{"--tag", "TAG", ""}]] std::vector<std::string_view> tag{};
    [[=flag{"--exclude-tag", "TAG", ""}]] std::vector<std::string_view> exclude_tag{};
    [[=flag{"--shuffle"}]] bool shuffle = false;
    [[=flag{"--seed", "N", ""}]] std::optional<std::uint64_t> seed{};
    [[=flag{"--repeat", "N", ""}]] std::uint32_t repeat = 1;
    [[=flag{"--reporter", "NAME", ""}]] std::string_view reporter{};
    [[=flag{"--output", "PATH", ""}]] std::string_view output{};
    [[=flag{"--break"}]] bool break_on_failure = false;
    [[=flag{"--isolate"}]] isolation isolate = isolation::off;
    [[=flag{"--timeout", "MS", ""}]] std::uint32_t timeout_ms = 0;
    [[=flag{"--jobs", "N", ""}]] std::uint32_t jobs = 1;
    [[=flag{"--shard", "INDEX/COUNT", ""}]] std::optional<shard_spec> shard{};
    [[=flag{"--child", true}]] bool child = false;
    [[=flag{"--map", true}]] std::uint64_t map = 0;
    [[=flag{"--resume-at", true}]] std::uint64_t resume_at = 0;
    [[=flag{"--only", true}]] std::optional<std::uint32_t> only{};
};

struct run_state {
    const program *prog = nullptr;
    options opt{};
    int argc = 0;
    char **argv = nullptr;
    reporter_ref out{};
    // Case indices in run order, repetitions included.
    std::vector<std::uint32_t> sequence{};
    std::vector<std::uint64_t> mask{};
    std::uint64_t seed = 0;
    const case_info *active = nullptr;
    bool this_failed = false;
    std::uint64_t case_start = 0;
    bool every_case = false, report_all = false;
    std::uint64_t passed = 0, failed_cases = 0, assertions = 0, exceptions = 0;
    std::uint64_t faults = 0, timeouts = 0, dropped = 0;
    bool infrastructure_error = false;
    madi::detail::page_view page;
};
extern run_state state;

// The summary of everything counted so far.
summary make_summary() noexcept;
// Records a case outcome decided outside the case itself (a child process ended).
void count_outcome(const case_info &, const case_result &) noexcept;
void absorb(const madi::detail::child_page &) noexcept;
// The supervising parent for --isolate, --jobs and --timeout (isolate.cpp).
int supervise() noexcept;
// Command line for a child: this executable, the parent's arguments, then `extra`.
std::wstring child_command(std::wstring_view extra);
}
