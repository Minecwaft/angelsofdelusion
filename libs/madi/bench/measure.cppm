module;
#include <windows.h>
#include <cstdio>
export module madi_measure;
import madi_work;
import std;
import madi.bench;

namespace {
struct observation {
    long long begin{}, entry{}, first{}, last{}, done{}, end{};
    unsigned count{};
    unsigned long long checksum{};
    double plain{}, scalar{};
    DWORD code{};
};
struct program {
    std::string_view label;
    std::wstring_view exe;
    std::wstring_view args{};
};
enum class workload { suite, failure, burst, micro };
struct benchmark_case {
    std::string_view name;
    workload kind;
    program subject;
    std::optional<program> baseline{};
};
constexpr unsigned seed = 17011;
constexpr program madi_suite{"Madi", L"madi_suite.exe"};
constexpr program madi_micro{"Madi decomposed", L"madi_micro.exe"};
constexpr program madi_plain{"Madi plain", L"madi_micro_plain.exe"};
constexpr program madi_isolate{"Madi isolated", L"madi_suite.exe", L"--isolate"};
constexpr benchmark_case cases[]{
    {"madi/suite", workload::suite, madi_suite},
    {"madi/failure", workload::failure, madi_suite},
    {"madi/burst", workload::burst, madi_suite},
    {"madi/micro", workload::micro, madi_micro},
    {"madi/plain-micro", workload::micro, madi_plain},
    {"madi/isolate", workload::suite, madi_isolate},
    {"compare/madi/decompose", workload::micro, madi_micro, madi_plain},
    {"compare/madi/isolate", workload::suite, madi_isolate, madi_suite},
};

struct handle {
    HANDLE value;
    ~handle() {
        if (value && value != INVALID_HANDLE_VALUE)
            CloseHandle(value);
    }
};
long long now() {
    LARGE_INTEGER v;
    QueryPerformanceCounter(&v);
    return v.QuadPart;
}
template <class T> using result = std::expected<T, std::string>;

result<std::filesystem::path> executable_dir() {
    std::wstring path(32768, L'\0');
    const auto size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!size || size >= path.size())
        return std::unexpected("cannot locate benchmark helpers");
    path.resize(size);
    return std::filesystem::path(path).parent_path();
}

HANDLE open_capture() {
    wchar_t dir[MAX_PATH + 1], name[MAX_PATH + 1];
    const auto len = GetTempPathW(static_cast<DWORD>(std::size(dir)), dir);
    if (!len || len >= std::size(dir) || !GetTempFileNameW(dir, L"mdb", 0, name))
        return INVALID_HANDLE_VALUE;
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    const auto file = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                  &inherit, OPEN_EXISTING, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,
                                  nullptr);
    if (file == INVALID_HANDLE_VALUE)
        DeleteFileW(name);
    return file;
}
result<std::string> read_capture(HANDLE file) {
    if (!SetFilePointerEx(file, {}, nullptr, FILE_BEGIN))
        return std::unexpected("cannot rewind benchmark capture");
    std::string text;
    char buffer[1 << 16];
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(file, buffer, sizeof buffer, &read, nullptr))
            return std::unexpected("cannot read benchmark capture");
        if (!read)
            return text;
        text.append(buffer, read);
    }
}
// Whitespace-separated numbers after a record prefix.
template <class... T> bool parse_fields(std::string_view text, T &...out) {
    auto next = [&](auto &value) {
        while (!text.empty() && text.front() == ' ')
            text.remove_prefix(1);
        auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (ec != std::errc{})
            return false;
        text.remove_prefix(end - text.data());
        return true;
    };
    return (next(out) && ...);
}

result<observation> launch(const std::filesystem::path &exe, std::wstring_view args, workload w) {
    const bool burst = w == workload::burst, micro = w == workload::micro;
    const bool fail = burst || w == workload::failure;
    const wchar_t *fault = fail ? (burst ? L"all" : L"1") : nullptr;
    if (!SetEnvironmentVariableW(L"MADI_BENCH_SEED", std::to_wstring(seed).c_str()))
        return std::unexpected("cannot set benchmark seed");
    if (!SetEnvironmentVariableW(L"MADI_BENCH_FAULT", fault) &&
        (fault || GetLastError() != ERROR_ENVVAR_NOT_FOUND))
        return std::unexpected("cannot set benchmark fault selection");

    handle output{open_capture()};
    if (output.value == INVALID_HANDLE_VALUE)
        return std::unexpected("cannot open benchmark capture");
    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = output.value;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION child{};
    std::wstring cmd = L"\"" + exe.wstring() + L"\"";
    if (!args.empty())
        cmd += L" " + std::wstring(args);
    observation r;
    r.begin = now();
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &child))
        return std::unexpected("CreateProcess failed: " + exe.display_string());
    handle process{child.hProcess}, thread{child.hThread};
    if (WaitForSingleObject(process.value, 60000) != WAIT_OBJECT_0) {
        if (TerminateProcess(process.value, 2))
            WaitForSingleObject(process.value, INFINITE);
        return std::unexpected("benchmark child timed out");
    }
    r.end = now();
    if (!GetExitCodeProcess(process.value, &r.code))
        return std::unexpected("missing exit status");
    auto text = read_capture(output.value);
    if (!text)
        return std::unexpected(text.error());
    const auto &captured = *text;

    const bool madi = exe.filename().native().starts_with(L"madi_");
    const std::string_view marker = madi ? " name=case_" : "running test case \"case_";
    std::array<bool, work::cases> seen{};
    unsigned observers = 0, failure_ids = 0;
    for (std::string_view rest = captured; !rest.empty();) {
        auto newline = rest.find('\n');
        std::string_view line = rest.substr(0, newline);
        rest = newline == rest.npos ? std::string_view{} : rest.substr(newline + 1);
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        if (burst) {
            if (auto pos = line.find(marker); pos != line.npos) {
                unsigned id{};
                auto first = line.data() + pos + marker.size();
                auto parsed = std::from_chars(first, line.data() + line.size(), id);
                if (parsed.ec != std::errc{} || id >= seen.size() || seen[id])
                    return std::unexpected(std::string("invalid or duplicate failure ID"));
                seen[id] = true;
                ++failure_ids;
            }
        }
        if (line.starts_with("OBS ")) {
            observation o;
            if (!parse_fields(line.substr(4), o.entry, o.first, o.last, o.done, o.count, o.checksum))
                return std::unexpected(std::string("invalid observer record"));
            // Under --isolate the parent and its child both report; the child ran the cases.
            if (!observers || o.count > r.count)
                r.entry = o.entry, r.first = o.first, r.last = o.last, r.done = o.done, r.count = o.count,
                r.checksum = o.checksum;
            ++observers;
        } else if (line.starts_with("MICRO ")) {
            auto fields = line.substr(6);
            auto space = fields.find(' ');
            auto name = fields.substr(0, space);
            double t{};
            if (space == fields.npos || !parse_fields(fields.substr(space), t))
                return std::unexpected(std::string("invalid micro-benchmark result"));
            (name == "plain" ? r.plain : r.scalar) = t;
        }
    }
    const bool isolated = args.find(L"--isolate") != args.npos;
    auto invalid = [&] {
        return std::unexpected(exe.filename().display_string() + " produced unexpected results (exit " + std::to_string(r.code) +
                               ")\n" + captured.substr(0, 1800));
    };
    if (r.code != unsigned(fail) || observers != (isolated ? 2u : 1u) || r.entry < r.begin || r.done <= r.entry || r.done > r.end)
        return invalid();
    if (micro) {
        if (!madi::bench::compare::valid_time(r.scalar) || !madi::bench::compare::valid_time(r.plain))
            return invalid();
    } else {
        std::uint64_t expected = 0;
        for (unsigned i = 0; i < work::cases; ++i)
            expected += work::contribution(i, work::value(seed, i));
        if (r.count != work::cases || r.checksum != expected || r.first < r.entry || r.last <= r.first || r.last > r.done)
            return invalid();
        if (fail && !captured.contains("case_0137"))
            return invalid();
    }
    if (burst && failure_ids != work::cases)
        return invalid();
    if (madi) {
        if (!captured.contains("LogTestSummary passed=") ||
            (fail && !captured.contains(burst ? "failed_assertions=2000" : "failed_assertions=1")))
            return invalid();
    } else if (!captured.contains(fail ? "failed" : "all tests passed")) {
        return invalid();
    }
    return r;
}

void help() {
    std::println("Usage: madi_bench --list | --case NAME");
    std::println("Example: madi_bench --case madi/suite");
}

void print_result(std::string_view label, const observation &r, double ns_per_tick, bool micro) {
    const double elapsed_ms = (r.end - r.begin) * ns_per_tick / 1e6;
    if (micro) {
        std::println("{:<25} {:>8.3f} ns/check median  plain loop {:>8.3f} ns/check  process {:>7.3f} ms",
                     label, r.scalar, r.plain, elapsed_ms);
    } else {
        const double body_ms = (r.last - r.first) * ns_per_tick / 1e6;
        std::println("{:<25} tests {:>8.3f} ms  process {:>8.3f} ms  {:>12.3g} tests/s",
                     label, body_ms, elapsed_ms, r.count * 1000.0 / body_ms);
    }
}

void print_change(std::string_view metric, madi::bench::compare::time_change change) {
    if (change.unchanged())
        std::println("{}: same time at displayed precision ({:.2f}x baseline rate).", metric, change.rate());
    else
        std::println("{}: {:.1f}% {} time ({:.2f}x baseline rate).",
                     metric, std::abs(change.percent()), change.direction(), change.rate());
}

result<void> run(const benchmark_case &selected) {
    auto bin = executable_dir();
    if (!bin)
        return std::unexpected(bin.error());
    LARGE_INTEGER frequency;
    if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0)
        return std::unexpected("cannot read the benchmark clock frequency");
    const double ns_per_tick = 1e9 / frequency.QuadPart;
    const bool micro = selected.kind == workload::micro;
    std::optional<observation> baseline;
    if (selected.baseline) {
        auto measured = launch(*bin / selected.baseline->exe, selected.baseline->args, selected.kind);
        if (!measured)
            return std::unexpected(measured.error());
        baseline = *measured;
    }
    auto subject = launch(*bin / selected.subject.exe, selected.subject.args, selected.kind);
    if (!subject)
        return std::unexpected(subject.error());

    std::println("madi_bench / {}  |  seed {}", selected.name, seed);
    if (micro)
        std::println("Work per helper: {} checks per batch, 15 measured epochs per check implementation", work::batch);
    else
        std::println("Work per helper: {} verified tests", subject->count);
    if (baseline)
        print_result(std::format("{} (baseline)", selected.baseline->label), *baseline, ns_per_tick, micro);
    print_result(selected.subject.label, *subject, ns_per_tick, micro);
    if (baseline) {
        const madi::bench::compare::time_change process{double(subject->end - subject->begin) / (baseline->end - baseline->begin)};
        const madi::bench::compare::time_change work{
            micro ? subject->scalar / baseline->scalar
                 : double(subject->last - subject->first) / (baseline->last - baseline->first)};
        if (!process.valid() || !work.valid())
            return std::unexpected("invalid timings for comparison");
        std::println("Single-run comparison (one helper launch per implementation)");
        print_change(micro ? "Median check time" : "Test execution", work);
        print_change("Whole process", process);
    }
    return {};
}
}

export int measure(int argc, char **argv) {
    const std::string_view command = argc > 1 ? argv[1] : "--help";
    if (argc <= 2 && command == "--help") {
        help();
        return 0;
    }
    if (argc == 2 && command == "--list") {
        for (const auto &c : cases)
            std::println("{}", c.name);
        return 0;
    }
    if (argc != 3 || command != "--case") {
        help();
        return 2;
    }
    const auto *selected = std::ranges::find(cases, std::string_view(argv[2]), &benchmark_case::name);
    if (selected == std::end(cases)) {
        std::println(stderr, "Unknown benchmark case '{}'. Use --list.", argv[2]);
        return 2;
    }
    if (auto result = run(*selected); !result) {
        std::println(stderr, "{}: {}", selected->name, result.error());
        return 1;
    }
    return 0;
}
