export module doro:macros;
import std;
import :api;
import :wire;
import :produce;
import :codec;
import :format;

export namespace doro::detail {
// Severity filtering happens before any argument is evaluated.
[[gnu::always_inline]] inline bool active(level l) noexcept {
    return enabled(l);
}
// Named values: Pieces...[i] precedes value i and the last piece follows the final value.
template <text Message, text... Pieces> struct named {
    template <class... T> static bool render(output &out, reader &in) {
        static_assert(sizeof...(Pieces) == sizeof...(T) + 1);
        out.append(Message.view());
        if constexpr (!Message.view().empty() && !Pieces...[0].view().empty())
            out.character(' ');
        template for (constexpr std::size_t i : std::define_static_array(std::views::iota(0uz, sizeof...(T)))) {
            out.append(Pieces...[i].view());
            render_value<T...[i]>(out, in);
        }
        out.append(Pieces...[sizeof...(T)].view());
        return true;
    }
};
template <text Message> struct formatted {
    template <class... T> static bool render(output &out, reader &in) {
        static constexpr std::format_string<decltype(format_arg<T>(in)) &...> checked{Message.view()};
        (void)checked;
        constexpr auto &form = compiled<Message>;
        if constexpr (form.plain) {
            template for (constexpr auto part : form.fields) {
                if constexpr (part.length)
                    out.append(Message.view().substr(part.offset, part.length));
                if constexpr (!part.literal_only() && part.index < sizeof...(T))
                    render_value<T...[part.index]>(out, in);
            }
            return true;
        } else {
            std::tuple<decltype(format_arg<T>(in))...> values{format_arg<T>(in)...};
            return std::apply([&](auto &...v) {
                return render_native<Message>(out, std::make_format_args(v...));
            }, values);
        }
    }
};

template <level L, text File, unsigned Line, class Renderer> struct callsite {
    // The producer half of a logging call. effects::forbid makes any reachable allocation,
    // I/O, blocking call, throw or unanalyzable operation a compile error at this call site.
    template <class... T>
    [[gnu::always_inline]] [[=std::meta::effects::forbid{producer_forbidden}]] static inline void
    submit(std::tuple<T...> &&args) noexcept {
        constexpr auto shape = (layout{} + ... + wire_layout<std::remove_cvref_t<T>>());
        // The site range is what lets an 8-byte header name this descriptor (header in doro:wire).
        [[gnu::section(".doro$s")]] static constexpr site descriptor{
            L, File.data, Line, shape.strings ? dynamic_size : shape.fixed,
            &Renderer::template render<std::remove_cvref_t<T>...>};
        auto &[...values] = args;
        auto visit = [&](auto &dest) { (capture(dest, values), ...); };
        if constexpr (shape.strings <= 32) {
            std::array<span_bytes, shape.strings> refs;
            measure lengths{refs.data(), shape.fixed};
            if constexpr (shape.strings != 0)
                visit(lengths);
            send<(shape.strings != 0)>(&descriptor, lengths.bytes, [&](auto &w) {
                pack dest{w, refs.data()};
                visit(dest);
            });
        } else {
            // Very large arrays of views use bounded speculative writes instead of a proportional stack.
            auto *entered = &producer_cursor();
            std::uint64_t pos;
            auto state = enter(*entered, pos);
            auto *lane = state == entered->fast_epoch ? entered->control : finish_admission(entered, state, pos);
            if (!lane)
                return;
            auto &cursor = *entered;
            constexpr auto overhead = sizeof(header) + sizeof(std::size_t);
            cursor.limit = lane->consumed.load(acquire) + lane->mask + 1;
            auto space = cursor.limit - pos;
            bounded_pack dest{{lane->bytes, lane->mask, pos + overhead}, 0, space - std::min<std::uint64_t>(space, overhead)};
            visit(dest);
            if (dest.used > lane->mask + 1 - overhead)
                count(lane->oversized);
            else if (space < overhead || dest.used > space - overhead)
                count(lane->full);
            else {
                wrapping head{lane->bytes, lane->mask, pos};
                prefix<true>(head, &descriptor, dest.used, timestamp());
                commit(cursor, *lane, pos, pos + ((overhead + dest.used + 7) & ~std::size_t{7}));
                return;
            }
            leave(cursor, pos);
        }
    }
    // The diagnostic for an unloggable argument names the caller's spelling of the field path.
    template <text... Names, class... T>
    [[gnu::always_inline]] static inline void checked_submit(std::tuple<T...> &&args) noexcept {
        static_assert(sizeof...(Names) == sizeof...(T));
        if constexpr ((... || wire_layout<std::remove_cvref_t<T>>().problem)) {
            template for (constexpr auto i : std::views::iota(0uz, sizeof...(T))) {
                constexpr auto item = wire_layout<std::remove_cvref_t<T...[i]>>();
                if constexpr (item.problem)
                    static_assert(false, std::string(item.problem) + std::string(Names...[i].view()) + item.path);
            }
        } else submit(std::move(args));
    }
};
template <class T>
using binding = std::conditional_t<std::is_scalar_v<std::remove_reference_t<T>>, std::remove_cvref_t<T>, T &&>;
template <class T> binding<T> bind(T &&value) noexcept {
    return static_cast<binding<T>>(value);
}

consteval void check_severity_schema(std::meta::info enumeration) {
    using namespace std::meta;
    std::vector<std::string> spellings;
    auto add = [&](std::string_view name) {
        if (name.empty())
            throw "a doro severity needs a macro spelling";
        for (auto suffix : {"", "F"}) {
            auto spelled = std::string(name) + suffix;
            if (std::ranges::contains(spellings, spelled))
                throw std::define_static_string("duplicate doro severity macro " + spelled);
            spellings.push_back(spelled);
        }
    };
    for (auto e : enumerators_of(enumeration)) {
        auto tags = annotations_of_with_type(e, ^^severity);
        if (tags.size() > 1)
            throw "one severity annotation per level";
        if (tags.empty())
            continue;
        auto s = extract<severity>(tags.front());
        add(s.macro);
        if (!s.alias.empty())
            add(s.alias);
    }
}
}

namespace doro::detail {
// Renders `value` exactly as render_leaf()/render_value would, or returns nothing when the
// constant cannot be folded (floating point, characters, unnamed enum values).
template <class T> consteval std::optional<std::string> folded_integer(std::meta::info c) {
    auto v = std::meta::extract<T>(c);
    char buffer[32];
    auto r = std::to_chars(buffer, buffer + sizeof(buffer), v);
    return std::string(buffer, r.ptr);
}
consteval std::optional<std::string> fold_constant(std::meta::info argument) {
    using namespace std::meta;
    if (!is_constant_expression(argument))
        return std::nullopt;
    auto type = dealias(remove_cvref(type_of(argument)));
    auto c = constant_of(argument);
    if (type == ^^bool)
        return extract<bool>(c) ? "true" : "false";
    if (is_enum_type(type)) {
        for (auto e : enumerators_of(type))
            if (constant_of(e) == c)
                return std::string(identifier_of(e));
        return std::nullopt;
    }
    static constexpr std::array integers{^^signed char,^^short,^^int,^^long,^^long long,
                                         ^^unsigned char,^^unsigned short,^^unsigned,^^unsigned long,^^unsigned long long};
    template for (constexpr auto integer : integers) {
        if (type == integer) return folded_integer<typename [:integer:]>(c);
    }
    return std::nullopt;
}
// A leading message is a string literal, possibly parenthesized or concatenated. constant_of
// rejects array lvalues, so the literal is recognized from the caller's tokens.
consteval bool message_literal(std::meta::info expression) {
    using namespace std::meta;
    auto type = remove_reference(type_of(expression));
    if (!is_array_type(type))
        return false;
    auto element = remove_cv(remove_extent(type));
    if (element != (^^char) && element != (^^char8_t))
        return false;
    auto tokens = tokenize(source_text_of(expression));
    for (auto t : tokens) {
        auto k = token_kind_of(t);
        if (k == token_kind::literal)
            continue;
        if (k != token_kind::punctuator)
            return false;
        auto p = punctuator_of(t);
        if (p != punctuator::left_paren && p != punctuator::right_paren)
            return false;
    }
    return !tokens.empty();
}
consteval std::meta::token_sequence expand(level severity, bool formatted, std::span<const std::meta::info> args) {
    using namespace std::meta;
    if (args.empty())
        throw "doro logging requires a message or value";
    auto first = args.front();
    auto location = source_location_of(first);
    auto path = std::string_view(location.file_name());
    auto slash = path.find_last_of("\\/");
    auto file = str_lit(slash == path.npos ? path : path.substr(slash + 1));
    token_sequence message = ^^{ "" };
    if (formatted || message_literal(first)) {
        message = ^^{ $first };
        args = args.subspan(1);
    }
    std::vector<token_sequence> names, refs, values, pieces;
    std::string piece;
    bool leading = true, captured = false;
    for (auto arg : args) {
        auto label = std::string(source_text_of(arg));
        if (!formatted) {
            piece += (leading ? "" : " ") + label + "=";
            leading = false;
            if (auto text = fold_constant(arg)) {
                // A constant argument costs no wire bytes and no writer work.
                piece += *text;
                continue;
            }
            pieces.push_back(token_sequence{str_lit(piece)});
            piece.clear();
        }
        captured = true;
        names.push_back(token_sequence{str_lit(label)});
        refs.push_back(^^{ ::doro::detail::binding<decltype(($arg))> });
        values.push_back(^^{ ::doro::detail::bind($arg) });
    }
    pieces.push_back(token_sequence{str_lit(piece)});
    auto renderer = formatted ? ^^{ ::doro::detail::formatted<$message> }
                              : ^^{ ::doro::detail::named<$message, ${pieces...}> };
    auto checked = !captured ? ^^{ checked_submit } : ^^{ template checked_submit<${names...}> };
    return ^^{
        (do {
            if (::doro::detail::active($severity)) {
                ::doro::detail::callsite<$severity, $file, ${location.line()}, $renderer>::$checked(
                    ::std::tuple<${refs...}>{${values...}});
            }
        })
    };
}
}

export namespace doro {
consteval {
    using namespace std::meta;
    detail::check_severity_schema(^^level);
    for (auto e : enumerators_of(^^level)) {
        auto tags = annotations_of_with_type(e, ^^severity);
        if (tags.empty())
            continue;
        auto s = extract<severity>(tags.front());
        auto generate = [&](auto name, bool formatted) {
            queue_injection(^^doro, ^^{
                template <class... Args> __macro $name(Args &&...args) {
                    return ::doro::detail::expand($e, ${formatted}, std::array<std::meta::info, sizeof...(Args)>{args...});
                }
            });
        };
        generate(id(s.macro), false);
        generate(id(s.macro, "F"), true);
        if (!s.alias.empty()) {
            generate(id(s.alias), false);
            generate(id(s.alias, "f"), true);
        }
    }
}
}

namespace doro::testing {
// Renders a formatted message from in-memory values through the same wire encoding and
// renderer the writer uses. Benchmarks and tests use it to check the writer half alone.
template <detail::text Message, class... T> std::string_view render(std::span<char> buffer, const T &...values) {
    constexpr auto shape = (detail::layout{} + ... + detail::wire_layout<T>());
    static_assert(shape.strings == 0, "testing::render takes fixed-size values");
    std::array<std::byte, shape.fixed + 1> payload;
    detail::contiguous w{payload.data()};
    detail::pack dest{w, nullptr};
    (detail::capture(dest, values), ...);
    detail::reader in{payload};
    auto drop = [](detail::output &o) { o.used = 0; };
    detail::output out{buffer.data(), buffer.size(), 0, drop};
    (void)detail::formatted<Message>::template render<T...>(out, in);
    return {buffer.data(), out.used};
}
}
