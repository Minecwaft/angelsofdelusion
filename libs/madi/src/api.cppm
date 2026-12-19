export module madi:api;
import std;
import hoshino;
export import :common;

namespace madi::detail {
using hoshino::reflection::reject;
using hoshino::reflection::name_of;
using hoshino::reflection::check_effects;
consteval void check_test(std::meta::info fn);
}

export namespace madi {
struct Suite {
    std::string_view suite;
    std::string_view name;
    consteval Suite(std::string_view group = {}, std::string_view display = {})
        : suite(std::define_static_string(group)), name(std::define_static_string(display)) {}
    consteval void on_function_defined(std::meta::info fn) const { detail::check_test(fn); }
};
// [[=madi::shared]] on a fixture type: one instance serves every case that takes it.
struct shared_t {};
inline constexpr shared_t shared{};
// [[=madi::constant]] on a constexpr test: the build also runs it during compilation.
struct constant_t {};
inline constexpr constant_t constant{};
// [[=madi::timeout{500}]] (milliseconds). The case runs in its own child process.
struct timeout {
    std::uint32_t milliseconds;
    consteval timeout(std::uint32_t ms) : milliseconds(ms) {}
    consteval timeout(std::chrono::milliseconds ms) : milliseconds(static_cast<std::uint32_t>(ms.count())) {}
};
// The case passes only if its child process ends with this native status or exit code.
struct expect_fault {
    std::uint32_t status;
};
struct expect_exit {
    std::uint32_t code;
};

// Arguments to build_runner. Empty lists select the defaults.
struct runner {
    std::vector<std::meta::info> reporters{};
    bool exceptions = true;
};

enum class death : unsigned char { none, fault, exit };
struct case_info {
    const char *suite;
    const char *name;
    const char *const *tags;
    std::uint32_t tag_count;
    std::uint32_t index;
    std::uint32_t timeout_ms;
    std::uint32_t expect_code;
    death expect;
    bool alone; // runs in its own child process (a death expectation or a timeout)
    std::span<const char *const> tag_list() const noexcept { return {tags, tag_count}; }
};
struct run_info {
    std::size_t total;
    bool verbose;
    bool child;       // a child process of --isolate, --jobs or a death test: the parent summarizes
    bool supervising; // the parent of --isolate, --jobs or --timeout: children run the cases
    std::string_view output{}; // --output PATH, for reporters that write a file; empty if absent
};
struct failure {
    const char *file;
    unsigned line;
    std::string_view expression;
    std::string_view left, right;    // operand values of a decomposed comparison
    std::string_view pattern, value; // EXPECT_MATCH!
    bool contract;                   // a contract violation; expression is the predicate
};
enum class outcome : unsigned char { passed, failed, crashed, faulted, timed_out, wrong_death };
struct case_result {
    outcome result;
    std::uint32_t status; // native status for faulted and wrong_death
    std::uint64_t elapsed_ns;
};
struct summary {
    std::uint64_t passed, failed, failed_assertions, exceptions;
    std::uint64_t faults, timeouts, dropped_worker_assertions;
    std::uint64_t seed;
    bool shuffled;
};
}

namespace madi::detail {
template <class T> concept scalar_value = std::is_arithmetic_v<T> || std::is_enum_v<T>;


using hoshino::reflection::annotations_from;
// The parameter rules shared by the declaration hook and the generator. `rows` reflects the
// row type of a cases annotation, or is null.
consteval void check_signature(std::meta::info fn, std::meta::info rows) {
    hoshino::reflection::check_signature(fn, rows, {
        .shape = "madi::Suite requires a non-deleted void() function, a fixture reference or cases parameters",
        .arity = "madi::cases rows do not match the test's parameters",
        .fixture = "a madi fixture must be default-constructible"});
}
consteval void check_test(std::meta::info fn) {
    using namespace std::meta;
    if (is_function_template(fn))
        return; // checked per type by the generator
    auto rows = annotations_from(fn, ^^cases);
    if (rows.size() > 1)
        reject("a madi test takes at most one cases annotation", fn);
    check_signature(fn, rows.empty() ? info{} : template_arguments_of(type_of(rows[0]))[0]);
}
}
