export module madi.bench:discover;
import std;
import hoshino;
import :api;
import :measure;
import :report;
import madi;

namespace madi::bench::detail {
// What a case function is asked to do. `profile` runs exactly `iterations` calls of the case
// itself (never its relative{} baseline) and reports nothing: the --profile worker mode.
struct request {
    bool profile;
    std::uint64_t iterations;
    adaptive settings;
};
// Case functions are deliberately not noexcept: a benchmark that throws propagates to the
// runtime's noexcept boundary (std::terminate) instead of adding a landing pad to the frame
// holding measure()'s epoch loop.
struct case_entry {
    const case_info *info;
    void (*run)(const request &);
};
struct reporter_choice {
    const char *name;
    reporter_ref (*make)() noexcept;
};
struct program {
    const case_entry *cases;
    std::uint32_t count;
    const reporter_choice *reporters;
    std::uint32_t reporter_count;
};
int run(int argc, char **argv, const program &) noexcept;
void finished(const case_info &, const result<sample> &) noexcept;
void finished(const case_info &, const result<pair_sample> &) noexcept;

struct entry {
    std::meta::info callable; // the function or template specialization to call
    std::string name;
    std::meta::info fixture{};  // F when the benchmark takes F&
    std::meta::info row_ref{};  // row_value<...> for a cases{} case
    std::size_t row_arity = 0;
    bool tuple_row = false;
    std::vector<std::string_view> tags{};
    throughput work{};
    const char *baseline = nullptr;
};


using engine::fixture_of;

// One pass over a declaration's annotations, then one entry per type or row.
consteval void expand(std::meta::info decl, std::span<const std::meta::info> notes, std::vector<entry> &out) {
    using namespace std::meta;
    entry base{.callable = decl};
    std::optional<Benchmark> mark;
    unsigned marks = 0, type_notes = 0, row_notes = 0, works = 0, relatives = 0;
    info type_note{}, rows{};
    for (auto a : notes) {
        const info t = remove_cv(type_of(a));
        if (t == ^^Benchmark) {
            ++marks;
            mark = extract<Benchmark>(a);
        } else if (t == ^^madi::tag) {
            base.tags.push_back(extract<madi::bench::tag>(a).name);
        } else if (t == ^^madi::types) {
            ++type_notes;
            type_note = a;
        } else if (t == ^^throughput) {
            ++works;
            base.work = extract<throughput>(a);
        } else if (t == ^^relative) {
            ++relatives;
            base.baseline = extract<relative>(a).baseline;
        } else if (has_template_arguments(t) && template_of(t) == ^^madi::cases) {
            ++row_notes;
            rows = a;
        }
    }
    if (marks != 1)
        reject("madi benchmark requires one annotation", decl);
    if (mark->group.empty() || mark->name.empty())
        reject("madi benchmark requires a group and name", decl);
    if (works > 1 || relatives > 1 || row_notes > 1)
        reject("a madi benchmark takes at most one throughput, relative and args annotation", decl);
    if (!is_function(decl) && !is_function_template(decl))
        reject("madi benchmark requires a non-deleted void() function, a fixture reference or args parameters",
               decl);
    base.name = std::string(mark->group) + "/" + std::string(mark->name);

    if (is_function_template(decl)) {
        if (type_notes != 1 || template_parameters_of(decl).size() != 1 ||
            std::ranges::contains(template_parameter_list(decl), ^^{...}.front()))
            reject("madi benchmark template requires one type parameter and a madi::bench::types annotation", decl);
        if (rows != info{})
            reject("madi::bench::cases does not apply to benchmark templates", decl);
        auto list = extract<types>(type_note);
        engine::each_type(decl, {list.list, list.count}, "madi::bench::types", [&](info spec, info, std::string suffix) {
            check_signature(spec, {});
            auto e = base;
            e.callable = spec;
            e.fixture = fixture_of(spec);
            e.name += suffix;
            out.push_back(std::move(e));
        });
        return;
    }
    if (type_notes)
        reject("madi::bench::types applies to a benchmark template", decl);
    const info row_type = engine::row_type_of(rows);
    check_signature(decl, row_type);
    if (row_type == info{}) {
        base.fixture = fixture_of(decl);
        out.push_back(std::move(base));
        return;
    }
    base.tuple_row = engine::tuple_row(row_type);
    base.row_arity = parameters_of(decl).size();
    engine::each_row<true>(rows, [&](std::size_t, info ref, std::string suffix) {
        auto e = base;
        e.row_ref = ref;
        e.name += suffix;
        out.push_back(std::move(e));
    });
}

// Benchmarks may sit on types or aliases only to be rejected, so the walk visits them too.
consteval void collect(std::vector<entry> &out) {
    engine::walk(^^::, ^^Benchmark, ^^madi::bench, "madi_bench_generated", true,
                 [&](std::meta::info m, std::span<const std::meta::info> notes) { expand(m, notes, out); });
}

consteval bool has_reset(std::meta::info fixture) {
    using namespace std::meta;
    for (auto m : members_of(fixture, access_context::unprivileged()))
        if ((is_function(m) || is_function_template(m)) && has_identifier(m) && identifier_of(m) == "reset")
            return true;
    return false;
}
// Untimed setup for one side of a case: the fixture or the hidden row, then `body` (the timed
// call as a lambda) and `reset` (run before every epoch).
consteval std::meta::token_sequence setup(const entry &e, std::string_view side) {
    using namespace std::meta;
    auto fx = id(side, "_fixture"), row = id(side, "_row"), body = id(side, "_body"), reset = id(side, "_reset");
    token_sequence out, call;
    if (e.fixture != info{}) {
        auto f = e.fixture;
        out += ^^{ alignas(alignof($f) > 64 ? alignof($f) : 64) $f $fx{}; };
        call = ^^{ ${e.callable}($fx) };
    } else if (e.row_ref != info{}) {
        auto hide_row = substitute(^^hide, {remove_cvref(type_of(e.row_ref))});
        out += ^^{
            auto $row = ${e.row_ref};
            ${hide_row}($row);
        };
        if (e.tuple_row) {
            auto get = [row](std::size_t k) { return ^^{ std::get<${k}>($row) }; };
            call = ^^{ ${e.callable}(${std::views::iota(0uz, e.row_arity) | std::views::transform(get)...}) };
        } else {
            call = ^^{ ${e.callable}($row) };
        }
    } else {
        call = ^^{ ${e.callable}() };
    }
    out += ^^{ auto $body = [&]() noexcept(noexcept($call)) { $call; }; };
    if (e.fixture != info{} && has_reset(e.fixture))
        out += ^^{ auto $reset = [&]() noexcept(noexcept($fx.reset())) { $fx.reset(); }; };
    else
        out += ^^{ ${^^no_reset} $reset{}; };
    return out;
}

consteval void generate(runner config) {
    using namespace std::meta;
    std::vector<entry> found;
    collect(found);
    // Benchmarks reached twice through re-exports are one case.
    std::vector<entry> entries;
    for (const auto *e : engine::order(
             found, [](const entry &e) { return std::array<std::string_view, 1>{e.name}; },
             [](const entry &a, const entry &b) { return a.callable == b.callable && a.row_ref == b.row_ref; },
             "duplicate madi benchmark name: ", [](const entry &e) { return e.name; },
             [](const entry &e) { return e.callable; }))
        entries.push_back(*e);
    std::vector<token_sequence> decls, table;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const auto &e = entries[i];
        const entry *base = nullptr;
        if (e.baseline) {
            auto found = std::ranges::lower_bound(entries, std::string_view(e.baseline), {}, &entry::name);
            if (found == entries.end() || found->name != e.baseline)
                reject(std::format("madi::bench::relative names an unknown benchmark: {}", e.baseline), e.callable);
            if (&*found == &e)
                reject("madi::bench::relative names the benchmark itself", e.callable);
            base = &*found;
        }
        auto info_name = id("info_", i), fn_name = id("case_", i), tags_name = id("tags_", i);
        token_sequence tags_ref = ^^{ nullptr };
        if (!e.tags.empty()) {
            auto literal = [](std::string_view t) { return token_sequence{str_lit(t)}; };
            decls.push_back(^^{ static constexpr const char *$tags_name[] = {${e.tags | std::views::transform(literal)...}}; });
            tags_ref = ^^{ $tags_name };
        }
        const token_sequence baseline_ref = base ? ^^{ ${str_lit(base->name)} } : ^^{ nullptr };
        const token_sequence side_a = setup(e, "a"), side_b = base ? setup(*base, "b") : token_sequence{};
        const token_sequence measured =
            base ? ^^{
                $side_b
                ${^^finished}($info_name, ::madi::bench::measure_pair(b_body, b_reset, a_body, a_reset, req.settings));
            }
                 : ^^{ ${^^finished}($info_name, ::madi::bench::measure(a_body, req.settings, 1, a_reset)); };
        decls.push_back(^^{
            static constexpr ::madi::bench::case_info $info_name{
                ${str_lit(e.name)}, ${static_cast<std::uint32_t>(i)}, ${static_cast<std::uint32_t>(e.tags.size())},
                $tags_ref, ${e.work.items}, ${e.work.bytes}, $baseline_ref};
            static void $fn_name(const ${^^request} &req) {
                $side_a
                if (req.iterations) {
                    a_reset();
                    auto fixed_run = ::madi::bench::measure(a_body, ::madi::bench::fixed{req.iterations});
                    if (!req.profile)
                        ${^^finished}($info_name, fixed_run);
                    return;
                }
                $measured
            }
        });
        table.push_back(^^{ {&$info_name, &$fn_name} });
    }
    if (config.reporters.empty())
        config.reporters = {^^console_reporter, ^^csv_reporter};
    std::vector<token_sequence> commands;
    for (auto [spelling, fn] : config.commands) {
        using plain = int();
        using argv_form = int(int, char **);
        const bool with_args = type_of(fn) == dealias(^^argv_form);
        if (!is_function(fn) || (!with_args && type_of(fn) != dealias(^^plain)))
            reject("a madi bench runner command must be int(int, char **) or int()", fn);
        commands.push_back(with_args
                        ? ^^{ if (argc > 1 && std::string_view(argv[1]) == ${str_lit(spelling)}) return ${fn}(argc, argv); }
                        : ^^{ if (argc > 1 && std::string_view(argv[1]) == ${str_lit(spelling)}) return ${fn}(); });
    }
    const auto [makers, choices] =
        engine::reporters(config.reporters, ^^::madi::bench::reporter_ref, [](info) { return ^^{}; });
    auto count = static_cast<std::uint32_t>(entries.size());
    auto reporters = static_cast<std::uint32_t>(config.reporters.size());
    auto table_ref = entries.empty() ? ^^{ nullptr } : ^^{ cases };
    auto table_decl = entries.empty() ? ^^{} : ^^{ static constexpr ${^^case_entry} cases[] = {${table...}}; };
    queue_injection(^^::, ^^{
        namespace madi_bench_generated {
        ${decls...; ^^{}}
        $table_decl
        ${makers...; ^^{}}
        static constexpr ${^^reporter_choice} reporters[] = {${choices...}};
        static constexpr ${^^program} program{$table_ref, $count, reporters, $reporters};
        }
        int main(int argc, char **argv) {
            ${commands...; ^^{}}
            return ${^^run}(argc, argv, madi_bench_generated::program);
        }
    });
}
}

export namespace madi::bench {
consteval void build_runner(runner config = {}) {
    engine::guarded("", [&] { detail::generate(std::move(config)); });
}
}
