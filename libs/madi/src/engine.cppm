export module madi:engine;
import std;
import hoshino;

export namespace madi::engine {
using hoshino::reflection::reject;


// A cases{} row as a static object the generated call can name.
template <auto Rows, std::size_t I> inline constexpr const auto &row_value = Rows.rows[I];

// "1, 2, 3" when every element prints during compilation, otherwise nullptr.
template <auto Rows, std::size_t I, bool Bare> consteval const char *make_row_label() {
    using Row = std::remove_cvref_t<decltype(Rows.rows[I])>;
    if constexpr (!hoshino::reflection::label_printable<Row>()) {
        return nullptr;
    } else {
        char storage[512];
        hoshino::text_buffer out{storage, sizeof storage};
        hoshino::reflection::visit_row(Rows.rows[I], [&](std::size_t i, const auto &v) consteval {
            if (i) out.put(", ");
            if constexpr (Bare) hoshino::format_value(out, v, hoshino::bare_format);
            else hoshino::format_value(out, v);
        });
        return out.truncated ? nullptr : std::define_static_string(out.view());
    }
}
template <auto Rows, std::size_t I, bool Bare> inline constexpr const char *row_label = make_row_label<Rows, I, Bare>();

// F when the callable takes exactly one F& (a fixture), otherwise null.
consteval std::meta::info fixture_of(std::meta::info fn) {
    using namespace std::meta;
    auto params = parameters_of(fn);
    if (params.size() == 1 && is_lvalue_reference_type(type_of(params[0])))
        return remove_reference(type_of(params[0]));
    return {};
}

consteval std::string_view module_group(std::meta::info decl, std::string_view what) {
    using namespace std::meta;
    if (!has_owning_module(decl)) reject(std::format("{} needs a group name outside a named module", what), decl);
    auto name = module_name_of(decl);
    if (auto partition = module_partition_of(decl); !partition.empty()) name = partition;
    if (auto dot = name.find_last_of(".:"); dot != std::string_view::npos) name.remove_prefix(dot + 1);
    return name;
}

template <class Visit>
consteval void walk(std::meta::info scope, std::meta::info mark, std::meta::info library, std::string_view generated,
                    bool types, Visit &&visit) {
    using namespace std::meta;
    for (auto m : members_of(scope, access_context::unprivileged())) {
        if (is_namespace_alias(m)) continue;
        if (is_namespace(m)) {
            if (!annotations_of_with_type(m, mark).empty())
                reject(std::format("{} applies to a function, not a namespace", display_string_of(mark)), m);
            if (!hoshino::reflection::skip_namespace(m, library, generated)) walk(m, mark, library, generated, types, visit);
            continue;
        }
        if (!is_function(m) && !is_function_template(m) && !is_variable(m) && !(types && (is_type(m) || is_type_alias(m))))
            continue;
        auto notes = annotations_of(m);
        for (auto a : notes)
            if (remove_cv(type_of(a)) == mark) {
                visit(m, std::span<const std::meta::info>(notes));
                break;
            }
    }
}

// One make(specialization, type, "<type>") per listed type; a type the template rejects is a
// compile error naming the declaration.
template <class Make>
consteval void each_type(std::meta::info decl, std::span<const std::meta::info> list, std::string_view label,
                         Make &&make) {
    using namespace std::meta;
    for (auto t : list) {
        if (!can_substitute(decl, {t}))
            reject(std::format("{}: {} cannot be instantiated with {}", label, identifier_of(decl), display_string_of(t)),
                   decl);
        make(substitute(decl, {t}), t, "<" + std::string(display_string_of(t)) + ">");
    }
}
// True when rows of this type spread over the parameters (std::apply) instead of being one argument.
consteval bool tuple_row(std::meta::info row_type) {
    using namespace std::meta;
    return is_complete_type(substitute(^^std::tuple_size, {remove_cvref(row_type)}));
}
consteval std::meta::info row_type_of(std::meta::info note) {
    return note == std::meta::info{} ? std::meta::info{} : std::meta::template_arguments_of(std::meta::type_of(note))[0];
}
// One make(index, row_value reflection, "(label)" or "/index") per row of the annotation.
template <bool Bare, class Make> consteval void each_row(std::meta::info note, Make &&make) {
    using namespace std::meta;
    const auto rows = constant_of(note);
    const auto count = extract<std::size_t>(template_arguments_of(type_of(note))[1]);
    for (std::size_t i = 0; i < count; ++i) {
        auto ref = substitute(^^row_value, {rows, reflect_constant(i)});
        auto label = extract<const char *>(substitute(^^row_label, {rows, reflect_constant(i), reflect_constant(Bare)}));
        make(i, ref, label ? "(" + std::string(label) + ")" : "/" + std::to_string(i));
    }
}

template <class T, class Key, class Same, class Display, class Where>
consteval std::vector<const T *> order(const std::vector<T> &items, Key key, Same same, std::string_view duplicate,
                                       Display display, Where where) {
    struct keyed_entry {
        std::uint64_t high, low;
        const T *item;
    };
    std::vector<keyed_entry> keyed;
    keyed.reserve(items.size());
    for (const auto &c : items) {
        std::uint64_t word[2]{};
        std::size_t at = 0;
        for (std::string_view part : key(c)) {
            for (std::size_t k = 0; k < part.size() && at < 16; ++k, ++at)
                word[at / 8] |= std::uint64_t{static_cast<unsigned char>(part[k])} << (56 - 8 * (at % 8));
            ++at; // the zero separator
        }
        keyed.push_back({word[0], word[1], &c});
    }
    auto before = [&](const keyed_entry &a, const keyed_entry &b) {
        if (a.high != b.high) return a.high < b.high;
        if (a.low != b.low) return a.low < b.low;
        return key(*a.item) < key(*b.item);
    };
    // Generated suites often arrive in order. Check once before sorting,
    // using the same comparison for tied prefixes and duplicate keys.
    if (!std::ranges::is_sorted(keyed, before)) std::ranges::sort(keyed, before);
    std::vector<const T *> unique;
    unique.reserve(keyed.size());
    for (std::size_t i = 0; i < keyed.size(); ++i) {
        const T *c = keyed[i].item;
        if (i && keyed[i - 1].high == keyed[i].high && keyed[i - 1].low == keyed[i].low &&
            key(*unique.back()) == key(*c)) {
            if (same(*unique.back(), *c)) continue;
            reject(std::format("{}{}", duplicate, display(*c)), where(*c));
        }
        unique.push_back(c);
    }
    return unique;
}

struct reporter_table {
    std::vector<std::meta::token_sequence> makers, choices;
};
template <class Extra>
consteval reporter_table reporters(std::span<const std::meta::info> types, std::meta::info ref, Extra extra) {
    using namespace std::meta;
    reporter_table out;
    for (std::size_t k = 0; k < types.size(); ++k) {
        auto r = types[k];
        auto make = id("make_reporter_", k);
        out.makers.push_back(^^{
            static ${ref} $make() noexcept {
                static $r instance;
                return ${ref}::bind(instance);
            }
        });
        const token_sequence more = extra(r);
        out.choices.push_back(^^{ {${str_lit(hoshino::reflection::reporter_name(r))}, &$make $more} });
    }
    return out;
}

// Runs a generator, rethrowing std::meta errors at the caller with their location in madi.
template <class Generate> consteval void guarded(std::string_view prefix, Generate generate) {
    try {
        generate();
    } catch (const std::meta::exception &e) {
        auto where = e.where();
        reject(std::format("{}{} ({}:{})", prefix, e.what(), where.file_name(), where.line()),
               e.from());
    }
}


// --filter GLOB (repeatable; a leading - excludes, any include must match), --tag TAG (any) and
// --exclude-tag TAG (none), the selection both runners accept.
inline bool selects(std::span<const std::string_view> filters, std::span<const std::string_view> tags,
                    std::span<const std::string_view> excluded, std::string_view name,
                    std::span<const char *const> carried) noexcept {
    bool any_include = false, included = false;
    for (auto f : filters) {
        if (f.starts_with('-')) {
            if (hoshino::glob(f.substr(1), name)) return false;
        } else {
            any_include = true;
            included = included || hoshino::glob(f, name);
        }
    }
    if (any_include && !included) return false;
    auto has = [&](std::string_view t) { return std::ranges::any_of(carried, [t](const char *x) { return t == x; }); };
    if (!tags.empty() && std::ranges::none_of(tags, has)) return false;
    return std::ranges::none_of(excluded, has);
}
}
