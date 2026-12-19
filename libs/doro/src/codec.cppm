export module doro:codec;
import hoshino;
import std;
import :api;
import :wire;
import :produce;

namespace doro::detail {
template <class Dest, class T> void capture(Dest &, const T &) noexcept;
template <class T> void render_value(output &, reader &);

struct derive_codec {
    consteval std::meta::token_sequence inject_members(std::meta::info specialization) const {
        using namespace std::meta;
        auto type = template_arguments_of(specialization)[0];
        std::vector<token_sequence> enc, dec;
        bool first = true;
        for (auto s : subobjects_of(type, access_context::unprivileged())) {
            auto t = remove_const(type_of(s));
            auto label = is_base(s) ? std::string(display_string_of(t)) : std::string(identifier_of(s));
            auto prefix = str_lit(std::string(first ? "" : ", ") + label + "=");
            first = false;
            dec.push_back(^^{ out.append($prefix); render_value<$t>(out, in); });
            enc.push_back(is_base(s) ? ^^{ capture(dest, static_cast<const $t &>(value)); }
                                     : ^^{ capture(dest, value.$s); });
        }
        auto name = has_identifier(type) ? identifier_of(type) : display_string_of(type);
        auto opening = str_lit(std::string(name) + "{");
        return ^^{
            static constexpr bool generated = true;
            template <class Dest> [[gnu::always_inline]] static inline void encode(Dest &dest, const T &value) noexcept { ${enc...; ^^{}} }
            static void render(output &out, reader &in) { out.append($opening); ${dec...; ^^{}} out.append("}"); }
        };
    }
};
template <class T> struct [[=derive_codec{}]] record_codec {};

// Raw copying is valid only when the object and wire representations coincide.
template <class T> consteval bool object_is_wire() {
    return match constexpr (category<T>()) -> bool {
        case kind::scalar or kind::enumeration => true;
        case kind::duration => sizeof(T) == sizeof(typename T::rep);
        case kind::array => object_is_wire<std::ranges::range_value_t<T>>() &&
                            sizeof(T) == extent<T>() * sizeof(std::ranges::range_value_t<T>);
        case kind::record => do {
            // Layout (no padding, bit-fields or pointers; bases allowed) is hoshino's byte-image check.
            bool exact = std::is_trivially_copyable_v<T> && requires { record_codec<T>::generated; } &&
                         !hoshino::wire_check(^^T, {.allow_bool = true, .allow_bases = true, .require_marker = false});
            template for (constexpr auto s : subobjects<T>()) {
                using S = [:std::meta::remove_const(std::meta::type_of(s)):];
                exact = exact && object_is_wire<S>();
            }
            do_return exact;
        };
        case _ => false;
    };
}
namespace layout_checks {
struct xyz {
    float x, y, z;
};
struct tagged : xyz {
    unsigned tag;
};
struct padded {
    char c;
    int i;
};
struct bits {
    unsigned a : 4, b : 28;
};
struct handwritten {
    int value;
};
struct timed {
    unsigned frame;
    std::chrono::microseconds took;
};
}
template <> struct record_codec<layout_checks::handwritten> {
    template <class Dest> static void encode(Dest &, const layout_checks::handwritten &) noexcept {}
    static void render(output &, reader &) {}
};
static_assert(object_is_wire<layout_checks::xyz>() && object_is_wire<layout_checks::tagged>());
static_assert(object_is_wire<std::array<layout_checks::xyz, 2>>());
static_assert(!object_is_wire<layout_checks::padded>() && !object_is_wire<layout_checks::bits>());
static_assert(!object_is_wire<layout_checks::handwritten>());
static_assert(!object_is_wire<layout_checks::timed>()); // 4 bytes of padding before took
static_assert(object_is_wire<std::chrono::nanoseconds>() && object_is_wire<std::array<std::chrono::milliseconds, 2>>());

template <class Dest, class T> [[gnu::always_inline]] inline void capture(Dest &dest, const T &value) noexcept {
    if constexpr (std::same_as<Dest, measure> && wire_layout<T>().strings == 0)
        return;
    else if constexpr (category<T>() == kind::record && object_is_wire<T>()) {
        if constexpr (std::same_as<Dest, bounded_pack>)
            dest.put(std::addressof(value), sizeof(T));
        else
            put_scalar(dest.w, value);
    } else
        match constexpr (category<T>()) {
            case kind::scalar or kind::enumeration => {
                if constexpr (std::same_as<Dest, bounded_pack>)
                    dest.put(std::addressof(value), sizeof(T));
                else
                    put_scalar(dest.w, value);
            }
            case kind::duration => capture(dest, value.count());
            case kind::string => dest.string(value);
            case kind::array => {
                for (const auto &element : value)
                    capture(dest, element);
            }
            case kind::record => record_codec<T>::encode(dest, value);
            case kind::unsupported => static_assert(false, "unsupported doro field");
        };
}
template <class T> auto scalar_value(reader &in) {
    T v = in.scalar<T>();
    if constexpr (std::same_as<T, wchar_t> || std::same_as<T, char8_t> || std::same_as<T, char16_t> ||
                  std::same_as<T, char32_t>)
        return static_cast<std::uint32_t>(v);
    else
        return v;
}
template <class V> void render_leaf(output &out, V value) {
    hoshino::format_value(out, value, hoshino::bare_format);
}
template <class T> void render_value(output &out, reader &in) {
    match constexpr (category<T>()) {
        case kind::scalar => render_leaf(out, scalar_value<T>(in));
        case kind::duration => render_leaf(out, T{in.scalar<typename T::rep>()});
        case kind::string => out.append(in.string());
        case kind::enumeration => {
            render_leaf(out, in.scalar<T>()); // the enumerator's name, or its value
        }
        case kind::array => {
            out.append("[");
            for (std::size_t i = 0; i < extent<T>(); ++i) {
                if (i)
                    out.append(", ");
                render_value<std::ranges::range_value_t<T>>(out, in);
            }
            out.append("]");
        }
        case kind::record => record_codec<T>::render(out, in);
        case kind::unsupported => static_assert(false, "unsupported doro field");
    };
}
// The value a rich format field sees: native scalars and views, or rendered text.
template <class T> auto format_arg(reader &in) {
    return match constexpr (category<T>()) {
        case kind::scalar => scalar_value<T>(in);
        case kind::duration => T{in.scalar<typename T::rep>()}; // chrono format specs apply
        case kind::string => in.string();
        case _ => do {
            std::string s;
            char buffer[256];
            auto spill = [&s](output &o) {
                s.append(o.data, o.used);
                o.used = 0;
            };
            output out{buffer, sizeof(buffer), 0, spill};
            render_value<T>(out, in);
            s.append(buffer, out.used);
            do_return s;
        };
    };
}
}
