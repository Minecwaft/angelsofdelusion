export module madi:expect;
import std;
import :api;
import :value;

namespace madi::detail {
namespace effects = std::meta::effects;
struct site {
    const char *file;
    unsigned line;
    const char *expression;
    const char *pattern; // EXPECT_MATCH! only
};
// Thrown instead of reporting while a [[=madi::constant]] test runs during compilation.
struct constant_failure {
    const site *where;
};

// Reporting is outside the system under test: these bounds keep forbid{} and
// EXPECT_EFFECTS! about the code being tested, not about madi's failure path.
[[gnu::cold]] [[=effects::trusted, =effects::performs{std::meta::effect_class::none}]] void
failed(const site &) noexcept;
[[gnu::cold]] [[=effects::trusted, =effects::performs{std::meta::effect_class::none}]] void
failed_compare(const site &, printer_fn, const void *, printer_fn, const void *) noexcept;
[[gnu::cold]] [[=effects::trusted, =effects::performs{std::meta::effect_class::none}]] void
failed_match(const site &, printer_fn, const void *) noexcept;

constexpr void fail(const site &s) {
    if consteval {
        throw constant_failure{&s};
    } else {
        failed(s);
    }
}
template <class L, class R> [[gnu::cold, gnu::noinline]] void fail_by_value(const site &s, L l, R r) noexcept {
    failed_compare(s, &print_erased<L>, std::addressof(l), &print_erased<R>, std::addressof(r));
}
template <class L, class R> constexpr void fail_compare(const site &s, const L &l, const R &r) {
    if consteval {
        throw constant_failure{&s};
    } else {
        if constexpr (std::is_scalar_v<L> && std::is_scalar_v<R>)
            fail_by_value<L, R>(s, l, r);
        else
            failed_compare(s, &print_erased<L>, std::addressof(l), &print_erased<R>, std::addressof(r));
    }
}
template <class V> constexpr void fail_match(const site &s, const V &v) {
    if consteval {
        throw constant_failure{&s};
    } else {
        failed_match(s, &print_erased<V>, std::addressof(v));
    }
}

consteval bool is_comparison(std::meta::operators op) {
    using enum std::meta::operators;
    return op == op_equals_equals || op == op_exclamation_equals || op == op_less || op == op_greater ||
           op == op_less_equals || op == op_greater_equals;
}
consteval bool decomposable(std::meta::info expr) {
    using namespace std::meta;
    return is_binary_operation(expr) && is_comparison(operator_of(expr)) && operands_of(expr).size() == 2;
}
// Scalars bind by value (bit-fields cannot bind to a reference); anything else by forwarding
// reference, which keeps temporaries alive and avoids copies.
consteval std::meta::token_sequence bind_operand(std::meta::info operand, std::meta::token_sequence name) {
    using namespace std::meta;
    auto t = remove_cvref(type_of(operand));
    if (is_arithmetic_type(t) || is_enum_type(t) || is_pointer_type(t) || is_null_pointer_type(t))
        return ^^{ auto $name = $operand; };
    return ^^{ auto &&$name = $operand; };
}
consteval std::meta::token_sequence site_for(std::meta::info expr, std::meta::token_sequence pattern = {}) {
    using namespace std::meta;
    auto where = source_location_of(expr);
    auto file = str_lit(where.file_name());
    auto text = str_lit(source_text_of(expr));
    auto line = where.line();
    auto pat = pattern.empty() ? ^^{ nullptr } : ^^{ $pattern };
    return ^^{ static constexpr ${^^site} madi_site{$file, $line, $text, $pat}; };
}
consteval std::meta::token_sequence expectation(std::meta::info expr, bool fatal) {
    using namespace std::meta;
    auto stop = fatal ? ^^{ return; } : ^^{};
    if (decomposable(expr)) {
        auto operands = operands_of(expr);
        // A reversed rewrite (C++20: `s == sv` calls operator==(sv, s)) lists == and != operands
        // in call order; report them in source order. Only these two are symmetric, and only
        // operands with a real location (literals may report none) are compared.
        if (auto o = operator_of(expr); o == op_equals_equals || o == op_exclamation_equals) {
            auto a = source_location_of(operands[0]), b = source_location_of(operands[1]);
            if (a.line() && b.line() && (a.line() > b.line() || (a.line() == b.line() && a.column() > b.column())))
                std::swap(operands[0], operands[1]);
        }
        auto op = tokenize(symbol_of(operator_of(expr)));
        auto left = bind_operand(operands[0], ^^{ madi_left });
        auto right = bind_operand(operands[1], ^^{ madi_right });
        // The specialization, not the template: interpolating a template before `(` draws
        // -Wmissing-template-keyword at every use.
        auto report = substitute(^^fail_compare, {remove_cvref(type_of(operands[0])), remove_cvref(type_of(operands[1]))});
        auto where = site_for(expr);
        return ^^{ (do {
            $left
            $right
            // Compared as lvalues: an operator taking an rvalue by value could move from the
            // operand, and the failure report below would then print the moved-from object.
            if (!static_cast<bool>(madi_left $op madi_right)) [[unlikely]] {
                $where
                $report(madi_site, madi_left, madi_right);
                $stop
            }
        }) };
    }
    auto where = site_for(expr);
    return ^^{ (do {
        if (!static_cast<bool>(($expr))) [[unlikely]] {
            $where
            ${^^fail}(madi_site);
            $stop
        }
    }) };
}
// stringize separates every token with a space ("{ . error : _ }"). Rejoin the punctuation so the
// report reads like the source ("{.error: _}").
consteval std::string tidy_spelling(std::string_view text) {
    std::string out;
    auto no_space_before = [](char c) { return c == ',' || c == ':' || c == '}' || c == ')' || c == ']' || c == '.' || c == '>'; };
    auto no_space_after = [](char c) { return c == '{' || c == '(' || c == '[' || c == '.' || c == '<'; };
    for (std::size_t i = 0; i < text.size(); ++i) {
        char c = text[i];
        if (c == ' ') {
            char prev = out.empty() ? ' ' : out.back();
            char next = i + 1 < text.size() ? text[i + 1] : ' ';
            if (out.empty() || no_space_after(prev) || no_space_before(next) || (prev == ':' && next == ':'))
                continue;
            if (prev == ':' && out.size() >= 2 && out[out.size() - 2] == ':')
                continue; // "std::errc" stays together
        }
        out += c;
    }
    return out;
}
consteval std::meta::token_sequence pattern_expectation(std::meta::info value, std::meta::token_sequence pattern,
                                                        bool fatal) {
    using namespace std::meta;
    auto stop = fatal ? ^^{ return; } : ^^{};
    auto bind = bind_operand(value, ^^{ madi_value });
    auto spelling = str_lit(tidy_spelling(stringize(pattern)));
    auto where = site_for(value, ^^{ $spelling });
    auto report = substitute(^^fail_match, {remove_cvref(type_of(value))});
    return ^^{ (do {
        $bind
        if (!match (madi_value, case $pattern)) [[unlikely]] {
            $where
            $report(madi_site, madi_value);
            $stop
        }
    }) };
}
}

export namespace madi {
template <detail::scalar_value T> __macro EXPECT(T expr) { return detail::expectation(expr, false); }
template <class T>
    requires(!detail::scalar_value<std::remove_cvref_t<T>>)
__macro EXPECT(T &&expr) { return detail::expectation(expr, false); }
template <detail::scalar_value T> __macro REQUIRE(T expr) { return detail::expectation(expr, true); }
template <class T>
    requires(!detail::scalar_value<std::remove_cvref_t<T>>)
__macro REQUIRE(T &&expr) { return detail::expectation(expr, true); }

// EXPECT_MATCH!(value, pattern): `match (value, case pattern)` must hold.
template <class T> __macro EXPECT_MATCH(T &&value, std::meta::token_sequence pattern) {
    return detail::pattern_expectation(value, pattern, false);
}
template <class T> __macro REQUIRE_MATCH(T &&value, std::meta::token_sequence pattern) {
    return detail::pattern_expectation(value, pattern, true);
}

template <class T> __macro EXPECT_EFFECTS(T &&call, forbid rule) {
    using namespace std::meta;
    auto bound = extract<forbid>(constant_of(rule));
    detail::check_effects(call, bound.classes,
                          std::format("madi::EXPECT_EFFECTS!({}) may perform a forbidden effect", source_text_of(call)));
    return ^^{ static_cast<void>(0) };
}
}
