export module madi:discover;
import std;
import hoshino;
import :api;
import :value;
import :report;
import :expect;
import :engine;

namespace madi::detail {
struct case_entry {
    const case_info *info;
    void (*run)() noexcept;
};
struct reporter_choice {
    const char *name;
    reporter_ref (*make)() noexcept;
    bool every_case; // `static constexpr bool every_case = true` on the reporter
};
struct program {
    const case_entry *cases;
    std::uint32_t count;
    void (*direct)(const std::uint64_t *mask) noexcept;
    const reporter_choice *reporters;
    std::uint32_t reporter_count;
    void (*teardown)() noexcept;
};
int run(int argc, char **argv, const program &) noexcept;
void begin_case(const case_info &) noexcept;
void end_case(const case_info &) noexcept;
[[gnu::cold]] void caught() noexcept;
[[gnu::cold]] void run_alone(std::uint32_t index) noexcept;

struct test_case {
    std::meta::info callable;  // the function or template specialization to call
    std::meta::info decl;      // the annotated declaration
    std::meta::info type_arg{}; // typed tests: the type the template was specialized with
    // Suite/tag literals have static storage. Reflection owns identifier and
    // module names. Never store a view into a movable generated name.
    std::string_view suite, stem;
    std::optional<std::string> expanded;
    std::vector<std::string_view> tags;
    constexpr std::string_view name() const {
        return expanded ? std::string_view(*expanded) : stem;
    }
    std::meta::info fixture{}; // fixture type, if the test takes F&
    bool shared_fixture = false;
    std::meta::info rows{};    // the cases annotation
    std::meta::info row_ref{}; // row_value<...> for this case
    bool tuple_row = false;
    std::size_t row = 0;
    bool constant = false;
    std::uint32_t timeout_ms = 0, expect_code = 0;
    death expect = death::none;
};



consteval void expand(std::meta::info decl, std::span<const std::meta::info> notes, std::vector<test_case> &out) {
    using namespace std::meta;
    test_case base{.callable = decl, .decl = decl};
    std::optional<Suite> suite;
    unsigned suites = 0, timeouts = 0, deaths = 0, row_notes = 0, type_notes = 0;
    info type_note{};
    for (auto a : notes) {
        const info t = remove_cv(type_of(a));
        if (t == ^^Suite) {
            ++suites;
            suite = extract<Suite>(a);
        } else if (t == ^^madi::tag) {
            base.tags.emplace_back(extract<madi::tag>(a).name);
        } else if (t == ^^constant_t) {
            base.constant = true;
        } else if (t == ^^timeout) {
            ++timeouts;
            base.timeout_ms = extract<timeout>(a).milliseconds;
        } else if (t == ^^expect_fault) {
            ++deaths;
            base.expect = death::fault, base.expect_code = extract<expect_fault>(a).status;
        } else if (t == ^^expect_exit) {
            ++deaths;
            base.expect = death::exit, base.expect_code = extract<expect_exit>(a).code;
        } else if (t == ^^types) {
            ++type_notes;
            type_note = a;
        } else if (has_template_arguments(t) && template_of(t) == ^^cases) {
            ++row_notes;
            base.rows = a;
        }
    }
    if (suites != 1)
        reject("madi::Suite requires one annotation on a non-deleted void() function", decl);
    if (timeouts > 1)
        reject("a madi test takes at most one timeout", decl);
    if (deaths > 1)
        reject("a madi test takes expect_fault or expect_exit, not both", decl);
    if (row_notes > 1)
        reject("a madi test takes at most one cases annotation", decl);
    base.suite = suite->suite.empty() ? engine::module_group(decl, "madi::Suite") : suite->suite;
    base.stem = suite->name.empty() ? identifier_of(decl) : suite->name;
    if (is_variable(decl))
        reject("madi::Suite applies to a function or a function template, not a variable", decl);
    const info row_type = engine::row_type_of(base.rows);

    if (is_function_template(decl)) {
        // [[=madi::types{^^int, ^^short}]] on a function template: one case per type, each a direct call to the specialization.
        if (type_notes != 1)
            reject("a madi test template needs one madi::types{...} annotation", decl);
        if (base.constant)
            reject("madi::constant does not apply to typed tests", decl);
        if (row_type != info{})
            reject("madi::cases does not apply to typed tests", decl);
        auto list = extract<types>(type_note);
        engine::each_type(decl, {list.list, list.count}, "madi::types", [&](info spec, info t, std::string suffix) {
            check_signature(spec, {});
            auto c = base;
            c.callable = spec;
            c.type_arg = t;
            c.expanded.emplace(std::string(c.stem) + suffix);
            if (auto params = parameters_of(spec); params.size() == 1) {
                c.fixture = remove_reference(type_of(params[0]));
                c.shared_fixture = !annotations_of_with_type(c.fixture, ^^shared_t).empty();
            }
            out.push_back(std::move(c));
        });
        return;
    }
    if (type_notes)
        reject("madi::types applies to a function template", decl);
    check_signature(decl, row_type);
    auto params = parameters_of(decl);
    if (row_type == info{} && params.size() == 1) {
        base.fixture = remove_reference(type_of(params[0]));
        base.shared_fixture = !annotations_of_with_type(base.fixture, ^^shared_t).empty();
    }
    if (base.constant && (!params.empty() || !is_declared_constexpr(decl)))
        reject("madi::constant requires a constexpr test without parameters", decl);
    if (row_type == info{}) {
        out.push_back(std::move(base));
        return;
    }
    base.tuple_row = engine::tuple_row(row_type);
    engine::each_row<false>(base.rows, [&](std::size_t i, info ref, std::string suffix) {
        auto r = base;
        r.row = i;
        r.row_ref = ref;
        r.expanded.emplace(std::string(r.stem) + suffix);
        out.push_back(std::move(r));
    });
}

consteval void collect(std::vector<test_case> &out) {
    engine::walk(^^::, ^^Suite, ^^madi, "madi_generated", false,
                 [&](std::meta::info m, std::span<const std::meta::info> notes) { expand(m, notes, out); });
}

consteval void run_constant(const test_case &c) {
    using namespace std::meta;
    try {
        if (is_noexcept(c.callable))
            extract<void (*)() noexcept>(c.callable)();
        else
            extract<void (*)()>(c.callable)();
    } catch (const constant_failure &f) {
        reject("madi constant test " + std::string(c.suite) + "/" + std::string(c.name()) + " failed at " + f.where->file + ":" +
                   std::to_string(f.where->line) + ": " + f.where->expression,
               c.decl);
    }
}

// A reporter opts into case_ended for every case with `static constexpr bool every_case = true`.
consteval bool reporter_every_case(std::meta::info r) {
    using namespace std::meta;
    for (auto m : static_data_members_of(r, access_context::unprivileged()))
        if (has_identifier(m) && identifier_of(m) == "every_case")
            return extract<const bool &>(m);
    return false;
}
}

export namespace madi {
namespace detail {
consteval void generate(runner config);
}
consteval void build_runner(runner config = {}) {
    engine::guarded("madi::build_runner: ", [&] { detail::generate(std::move(config)); });
}
consteval void detail::generate(runner config) {
    using namespace std::meta;
    using detail::test_case;
    std::vector<test_case> found;
    detail::collect(found);
    // Suites sort first; a key reached twice through a re-export is one case.
    const auto unique = engine::order(
        found, [](const test_case &c) { return std::array<std::string_view, 2>{c.suite, c.name()}; },
        [](const test_case &a, const test_case &b) {
            return a.callable == b.callable && a.row == b.row && a.type_arg == b.type_arg;
        },
        "duplicate madi suite and test name: ", [](const test_case &c) { return std::string(c.suite) + "/" + std::string(c.name()); },
        [](const test_case &c) { return c.decl; });
    for (const auto *c : unique)
        if (c->constant)
            detail::run_constant(*c);

    if (config.reporters.empty())
        config.reporters.push_back(^^stderr_reporter);

    std::vector<token_sequence> decls, table, direct, teardown;
    decls.reserve(2 * unique.size());
    table.reserve(unique.size());
    direct.reserve(unique.size());
    std::vector<info> shared_types;
    for (std::size_t i = 0; i < unique.size(); ++i) {
        const auto &c = *unique[i];
        auto info_name = id("info_", i);
        auto fn_name = id("case_", i);
        auto tags_name = id("tags_", i);
        auto tags = ^^{ nullptr };
        if (!c.tags.empty()) {
            auto literal = [](std::string_view t) { return token_sequence{str_lit(t)}; };
            decls.push_back(^^{ static constexpr const char *$tags_name[] = {${c.tags | std::views::transform(literal)...}}; });
            tags = ^^{ $tags_name };
        }
        const bool alone = c.expect != death::none || c.timeout_ms != 0;
        auto expect = reflect_constant(c.expect);
        decls.push_back(^^{
            static constexpr ::madi::case_info $info_name{
                ${str_lit(c.suite)}, ${str_lit(c.name())}, $tags, ${c.tags.size()}, ${i},
                ${c.timeout_ms}, ${c.expect_code}, $expect, ${alone}};
        });

        // The function to call: the test, or for a typed test its specialization.
        token_sequence callee = ^^{ ${c.callable} };
        token_sequence call;
        if (c.row_ref != info{}) {
            call = c.tuple_row ? ^^{ std::apply($callee, ${c.row_ref}); } : ^^{ $callee(${c.row_ref}); };
        } else if (c.fixture != info{} && c.shared_fixture) {
            std::size_t k = 0;
            while (k < shared_types.size() && shared_types[k] != c.fixture)
                ++k;
            if (k == shared_types.size()) {
                shared_types.push_back(c.fixture);
                auto storage = id("shared_storage_", k);
                auto object = id("shared_object_", k);
                auto get = id("shared_", k);
                auto f = c.fixture;
                decls.push_back(^^{
                    alignas($f) static unsigned char $storage[sizeof($f)];
                    static $f *$object = nullptr;
                    static $f &$get() {
                        if (!$object)
                            $object = ::new (static_cast<void *>($storage)) $f();
                        return *$object;
                    }
                });
                // Shared fixtures are destroyed in reverse order of first use.
                teardown.insert(teardown.begin(), ^^{
                    if ($object) {
                        std::destroy_at($object);
                        $object = nullptr;
                    }
                });
            }
            auto get = id("shared_", k);
            call = ^^{ $callee($get()); };
        } else if (c.fixture != info{}) {
            auto f = c.fixture;
            call = ^^{
                $f madi_fixture{};
                $callee(madi_fixture);
            };
        } else {
            call = ^^{ $callee(); };
        }
        auto body = config.exceptions ? ^^{ try { $call } catch (...) { ${^^detail::caught}(); } } : call;
        decls.push_back(^^{
            static void $fn_name() noexcept {
                ${^^detail::begin_case}($info_name);
                $body
                ${^^detail::end_case}($info_name);
            }
        });
        table.push_back(^^{ {&$info_name, &$fn_name} });
        auto word = reflect_constant(i / 64);
        auto bit = reflect_constant(std::uint64_t{1} << (i % 64));
        if (alone)
            direct.push_back(^^{ if (mask[$word] & $bit) ${^^detail::run_alone}(${static_cast<std::uint32_t>(i)}); });
        else
            direct.push_back(^^{ if (mask[$word] & $bit) $fn_name(); });
    }
    const auto [makers, choices] = engine::reporters(config.reporters, ^^::madi::reporter_ref, [](info r) {
        return ^^{, ${detail::reporter_every_case(r)} };
    });
    auto count = static_cast<std::uint32_t>(unique.size());
    auto reporters = static_cast<std::uint32_t>(config.reporters.size());
    auto table_ref = unique.empty() ? ^^{ nullptr } : ^^{ cases };
    auto table_decl = unique.empty() ? ^^{} : ^^{ static constexpr ${^^detail::case_entry} cases[] = {${table...}}; };
    queue_injection(^^::, ^^{
        namespace madi_generated {
        ${decls...; ^^{}}
        $table_decl
        static void direct([[maybe_unused]] const std::uint64_t *mask) noexcept { ${direct...; ^^{}} }
        static void teardown() noexcept { ${teardown...; ^^{}} }
        ${makers...; ^^{}}
        static constexpr ${^^detail::reporter_choice} reporters[] = {${choices...}};
        static constexpr ${^^detail::program} program{$table_ref, $count, &direct, reporters, $reporters, &teardown};
        }
        int main(int argc, char **argv) { return ${^^detail::run}(argc, argv, madi_generated::program); }
    });
}
}
