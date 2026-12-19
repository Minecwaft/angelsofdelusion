export module hoshino:format;
import std;
import :tools;

export namespace hoshino {
struct format_options {
    bool qualify_enums = true; // "color::red" and "color(7)" rather than "red" and "7"
    bool quote_text = true;    // quoted and escaped strings and characters
    int max_depth = 6;
    std::size_t max_elements = 32;
};
inline constexpr format_options bare_format{.qualify_enums = false, .quote_text = false};
template <class T> constexpr void format_value(auto &out, const T &value, const format_options &o = {});
}

namespace hoshino::format_detail {
template <class T, std::meta::info Template>
concept specialization_of = std::meta::has_template_arguments(^^T) && std::meta::template_of(^^T) == Template;

template <class P> consteval std::string_view unit_suffix() {
    using namespace std;
    if constexpr (same_as<P, nano>) return "ns";
    else if constexpr (same_as<P, micro>) return "us";
    else if constexpr (same_as<P, milli>) return "ms";
    else if constexpr (same_as<P, centi>) return "cs";
    else if constexpr (same_as<P, deci>) return "ds";
    else if constexpr (same_as<P, ratio<1>>) return "s";
    else if constexpr (same_as<P, kilo>) return "ks";
    else if constexpr (same_as<P, ratio<60>>) return "min";
    else if constexpr (same_as<P, ratio<3600>>) return "h";
    else if constexpr (same_as<P, ratio<86400>>) return "d";
    else if constexpr (P::den == 1) return define_static_string("[" + to_string(P::num) + "]s");
    else return define_static_string("[" + to_string(P::num) + "/" + to_string(P::den) + "]s");
}

template <class T> consteval std::string_view type_name() {
    using namespace std::meta;
    auto t = dealias(^^T);
    return std::define_static_string(has_identifier(t) ? identifier_of(t) : display_string_of(t));
}

constexpr void put_unsigned(auto &out, unsigned long long v, int base = 10) {
    if !consteval {
        char text[64];
        auto r = std::to_chars(text, text + sizeof text, v, base);
        for (auto *c = text; c != r.ptr; ++c) // to_chars spells hex digits in lowercase
            if (*c >= 'a') *c = static_cast<char>(*c - 'a' + 'A');
        out.put(std::string_view(text, r.ptr));
        return;
    }
    char digits[32];
    int n = 0;
    do {
        digits[n++] = "0123456789ABCDEF"[v % base];
        v /= base;
    } while (v);
    while (n)
        out.put(digits[--n]);
}
constexpr void put_escaped(auto &out, char c, char quote) {
    switch (c) {
    case '\n': out.put("\\n"); return;
    case '\r': out.put("\\r"); return;
    case '\t': out.put("\\t"); return;
    case '\\': out.put("\\\\"); return;
    case '\0': out.put("\\0"); return;
    default: break;
    }
    if (c == quote) {
        out.put('\\');
        out.put(c);
    } else if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) {
        out.put("\\x");
        auto u = static_cast<unsigned char>(c);
        out.put("0123456789ABCDEF"[u >> 4]);
        out.put("0123456789ABCDEF"[u & 15]);
    } else {
        out.put(c);
    }
}
constexpr void put_string(auto &out, std::string_view s);
constexpr void put_text(auto &out, std::string_view s, const format_options &o) {
    if (o.quote_text)
        put_string(out, s);
    else
        out.put(s);
}
constexpr void put_string(auto &out, std::string_view s) {
    out.put('"');
    for (char c : s) {
        if constexpr (requires { out.truncated; }) if (out.used + 4 >= out.capacity) {
            out.truncated = true;
            break;
        }
        put_escaped(out, c, '"');
    }
    out.put('"');
}

template <class T> constexpr void print_value(auto &out, const T &v, int depth, const format_options &o);

template <class T> constexpr void print_enum(auto &out, T v, const format_options &o) {
    template for (constexpr auto e : std::meta::enumerators_of(^^T)) {
        // extract, not [:e:]: naming a deprecated enumerator (std::errc has some) would warn.
        if (v == std::meta::extract<T>(e)) {
            constexpr std::string_view name = std::define_static_string(std::meta::identifier_of(e));
            if (o.qualify_enums) {
                out.put(type_name<T>());
                out.put("::");
            }
            out.put(name);
            return;
        }
    }
    if (!o.qualify_enums) {
        print_value(out, std::to_underlying(v), 0, o);
        return;
    }
    out.put(type_name<T>());
    out.put('(');
    print_value(out, std::to_underlying(v), 0, o);
    out.put(')');
}

template <class T> constexpr void print_fields(auto &out, const T &v, int depth, bool &first, const format_options &o) {
    using namespace std::meta;
    template for (constexpr auto b : bases_of(^^T, access_context::unprivileged())) {
        print_fields<typename [:type_of(b):]>(out, static_cast<const typename [:type_of(b):] &>(v), depth, first, o);
    }
    template for (constexpr auto m :
                  std::define_static_array(nonstatic_data_members_of(^^T, access_context::unprivileged()))) {
        if constexpr (has_identifier(m)) {
            constexpr std::string_view name = std::define_static_string(identifier_of(m));
            if (!first)
                out.put(", ");
            first = false;
            out.put(name);
            out.put('=');
            print_value(out, v.[:m:], depth + 1, o);
        }
    }
}

template <class T> constexpr void print_value(auto &out, const T &v, int depth, const format_options &o) {
    using U = std::remove_cvref_t<T>;
    if (depth > o.max_depth) {
        out.put("...");
    } else if constexpr (specialization_of<U, ^^std::chrono::duration>) {
        print_value(out, v.count(), depth, o);
        out.put(unit_suffix<typename U::period>());
    } else if constexpr (std::same_as<U, bool>) {
        out.put(v ? "true" : "false");
    } else if constexpr (std::same_as<U, char> || std::same_as<U, char8_t>) {
        if (!o.quote_text) {
            out.put(static_cast<char>(v));
            return;
        }
        out.put('\'');
        put_escaped(out, static_cast<char>(v), '\'');
        out.put('\'');
    } else if constexpr (std::same_as<U, std::nullptr_t>) {
        out.put("nullptr");
    } else if constexpr (std::is_integral_v<U>) {
        if (static_cast<std::make_unsigned_t<U>>(v) < 10) {
            out.put(static_cast<char>('0'+v));
            return;
        }
        if constexpr (std::is_signed_v<U>) {
            if (v < 0) {
                out.put('-');
                put_unsigned(out, 0ull - static_cast<unsigned long long>(v));
                return;
            }
        }
        put_unsigned(out, static_cast<unsigned long long>(v));
    } else if constexpr (std::is_floating_point_v<U>) {
        if consteval {
            out.put("<float>");
        } else {
            char digits[64];
            auto r = std::to_chars(digits, digits + sizeof digits, v);
            out.put(std::string_view(digits, r.ptr));
        }
    } else if constexpr (std::is_enum_v<U>) {
        print_enum(out, v, o);
    } else if constexpr (std::is_pointer_v<U> && std::convertible_to<U, std::string_view>) {
        if (v == nullptr)
            out.put("nullptr");
        else
            put_text(out, std::string_view(v), o);
    } else if constexpr (std::convertible_to<const U &, std::string_view>) {
        put_text(out, std::string_view(v), o);
    } else if constexpr (std::is_pointer_v<U> || std::is_member_pointer_v<U>) {
        if constexpr (std::is_pointer_v<U>) {
            if (v == nullptr) {
                out.put("nullptr");
                return;
            }
            if consteval {
                out.put("<pointer>");
            } else {
                out.put("0x");
                put_unsigned(out, reinterpret_cast<std::uintptr_t>(v), 16);
            }
        } else {
            out.put(v == nullptr ? "nullptr" : "<member pointer>");
        }
    } else if constexpr (specialization_of<U, ^^std::optional>) {
        if (v.has_value()) {
            out.put("optional(");
            print_value(out, *v, depth + 1, o);
            out.put(')');
        } else {
            out.put("nullopt");
        }
    } else if constexpr (specialization_of<U, ^^std::expected>) {
        if (v.has_value()) {
            out.put("value(");
            if constexpr (!std::is_void_v<typename U::value_type>)
                print_value(out, *v, depth + 1, o);
            out.put(')');
        } else {
            out.put("error(");
            print_value(out, v.error(), depth + 1, o);
            out.put(')');
        }
    } else if constexpr (specialization_of<U, ^^std::unexpected>) {
        out.put("unexpected(");
        print_value(out, v.error(), depth + 1, o);
        out.put(')');
    } else if constexpr (specialization_of<U, ^^std::variant>) {
        if (v.valueless_by_exception()) {
            out.put("valueless");
            return;
        }
        out.put("index<");
        put_unsigned(out, v.index());
        out.put(">(");
        std::visit([&](const auto &x) { print_value(out, x, depth + 1, o); }, v);
        out.put(')');
    } else if constexpr (specialization_of<U, ^^std::unique_ptr> || specialization_of<U, ^^std::shared_ptr>) {
        if (!v) {
            out.put("nullptr");
        } else {
            out.put("->");
            print_value(out, *v, depth + 1, o);
        }
    } else if constexpr (std::ranges::input_range<const U>) {
        out.put('[');
        std::size_t n = 0;
        for (const auto &x : v) {
            if (n)
                out.put(", ");
            if (n++ == o.max_elements) {
                out.put("...");
                break;
            }
            print_value(out, x, depth + 1, o);
        }
        out.put(']');
    } else if constexpr (requires { std::tuple_size<U>::value; }) {
        out.put('(');
        template for (constexpr auto i : std::views::iota(0uz, std::tuple_size_v<U>)) {
            if constexpr (i) out.put(", ");
            print_value(out, std::get<i>(v), depth + 1, o);
        }
        out.put(')');
    } else if constexpr (std::formattable<U, char>) {
        if consteval {
            out.put("<formatted>");
        } else {
            auto room = out.capacity - out.used;
            auto r = std::format_to_n(out.data + out.used, room, "{}", v);
            if (static_cast<std::size_t>(r.size) > room) {
                out.used = out.capacity;
                out.truncated = true;
            } else {
                out.used += static_cast<std::size_t>(r.size);
            }
        }
    } else if constexpr (std::is_union_v<U>) {
        out.put(type_name<U>());
        out.put("{?}");
    } else if constexpr (std::is_class_v<U>) {
        out.put(type_name<U>());
        out.put('{');
        bool first = true;
        print_fields<U>(out, v, depth, first, o);
        if (first && std::meta::has_inaccessible_nonstatic_data_members(^^U, std::meta::access_context::unprivileged()))
            out.put('?');
        out.put('}');
    } else {
        out.put("{?}");
    }
}

}

export namespace hoshino {
template <class T> constexpr void format_value(auto &out, const T &value, const format_options &o) {
    format_detail::print_value(out, value, 0, o);
}
}
