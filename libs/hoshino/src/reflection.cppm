export module hoshino:reflection;
import std;

export namespace hoshino {
template <std::size_t N> struct fixed_string {
    static_assert(N > 0);
    char data[N]{};
    consteval fixed_string() = default;
    template <class C> requires (std::same_as<C, char> || std::same_as<C, char8_t>)
    consteval fixed_string(const C (&s)[N]) {
        if (s[N - 1]) throw "fixed_string needs a terminator";
        for (std::size_t i = 0; i < N; ++i) data[i] = static_cast<char>(s[i]);
    }
    static constexpr std::size_t size() noexcept { return N - 1; }
    constexpr std::string_view view() const noexcept { return {data, size()}; }
    constexpr const char *c_str() const noexcept { return data; }
    template <std::size_t M> constexpr bool operator==(const fixed_string<M> &s) const noexcept { return view() == s.view(); }
    constexpr bool operator==(std::string_view s) const noexcept { return view() == s; }
    constexpr auto operator<=>(const fixed_string &) const noexcept = default;
};
struct describe {
    std::string_view text;
    consteval describe(std::string_view s) : text(std::define_static_string(s), s.size()) {}
};
template <class E> constexpr std::string_view enum_description(E value, std::string_view fallback = "unknown") noexcept {
    template for (constexpr auto e : std::meta::enumerators_of(^^E)) {
        constexpr auto description = std::meta::annotation_of<describe>(e);
        static_assert(description.has_value());
        if (value == [:e:])
            return description->text;
    }
    return fallback;
}
}


export namespace hoshino::reflection {
template <class E> requires std::is_enum_v<E>
constexpr std::string_view enum_name(E value, std::string_view fallback = "unknown") noexcept {
    template for (constexpr auto e : std::meta::enumerators_of(^^E))
        if (value == [:e:]) return std::meta::identifier_of(e);
    return fallback;
}
template <class E> requires std::is_enum_v<E>
constexpr std::optional<E> enum_from_name(std::string_view name) noexcept {
    template for (constexpr auto e : std::meta::enumerators_of(^^E))
        if (name == std::meta::identifier_of(e)) return [:e:];
    return {};
}
template <class P> struct member_ptr_traits : member_ptr_traits<std::remove_cvref_t<P>> {};
template <class C, class T> struct member_ptr_traits<T C::*> {
    using owner = C;
    using field = T;
};
consteval bool is_std_array(std::meta::info t) {
    using namespace std::meta;
    t = dealias(remove_cv(t));
    return is_class_type(t) && has_template_arguments(t) && template_of(t) == ^^std::array;
}
consteval std::u8string to_u8(std::string_view text) {
    std::u8string out;
    for (char c : text)
        out.push_back(static_cast<char8_t>(c));
    return out;
}
[[noreturn]] consteval void reject(std::string_view why, std::meta::info subject) {
    throw std::meta::exception(to_u8(why), subject);
}
consteval std::string name_of(std::meta::info r) {
    using namespace std::meta;
    return has_identifier(r) ? std::string(identifier_of(r)) : std::string(display_string_of(r));
}
// Rejects `subject` when its effect summary intersects `forbidden`: std::meta::effects::require
// (P4395R3), which names the effect and the call chain that reaches it.
consteval void check_effects(std::meta::info subject, std::meta::effect_class forbidden, std::string_view what) {
    std::meta::effects::require(subject, forbidden, std::string(what) + ": ");
}
template <class T> consteval bool label_printable() {
    using U = std::remove_cvref_t<T>;
    if constexpr (std::is_integral_v<U> || std::is_enum_v<U> || std::convertible_to<const U &, std::string_view>)
        return true;
    else if constexpr (requires { std::tuple_size<U>::value; }) {
        template for (constexpr auto i : std::views::iota(0uz, std::tuple_size_v<U>))
            if (!label_printable<std::tuple_element_t<i, U>>()) return false;
        return true;
    }
    else
        return false;
}
// The erased slot type for one protocol operation: the implementation object comes first, const
// when the operation is.
template <class M> struct erased_slot;
template <class C, class R, class... A> struct erased_slot<R (C::*)(A...) noexcept> {
    using type = R (*)(void *, A...) noexcept;
};
template <class C, class R, class... A> struct erased_slot<R (C::*)(A...) const noexcept> {
    using type = R (*)(const void *, A...) noexcept;
};
}

export namespace hoshino {
struct interface_ref {
    std::string_view name;
    consteval interface_ref(std::string_view n) : name(std::define_static_string(n), n.size()) {}
    consteval void on_complete(std::meta::info protocol) const {
        using namespace std::meta;
        std::vector<token_sequence> slots, entries, methods;
        for (auto f : members_of(protocol, access_context::unprivileged())) {
            if (!is_function(f) || is_special_member_function(f) || is_static_member(f)) continue;
            if (!is_noexcept(f)) reflection::reject("hoshino::interface_ref: protocol operations must be noexcept", f);
            const auto op = id(identifier_of(f));
            const auto ret = return_type_of(f);
            const auto declaration = declaration_of(f);
            const auto spelled = ^^{ $declaration };
            const auto head = token_sequence(std::span(spelled.data(), spelled.size()));
            const auto args = argument_list_for(declaration);
            const auto call = args.empty() ? ^^{ object } : ^^{ object, $args };
            const auto self = is_const(f) ? ^^{ const T } : ^^{ T };
            slots.push_back(^^{ typename ::hoshino::reflection::erased_slot<decltype(&$f)>::type $op; });
            entries.push_back(^^{
                [](auto object, auto... a) noexcept -> $ret {
                    static_assert(noexcept(static_cast<$self *>(object)->$op(static_cast<decltype(a)>(a)...)),
                                  "interface_ref operations must be noexcept");
                    return static_cast<$self *>(object)->$op(static_cast<decltype(a)>(a)...);
                }
            });
            methods.push_back(^^{ $head { return table->$op($call); } });
        }
        const auto adapter = id(name);
        queue_injection(parent_of(protocol), ^^{
            class $adapter {
                struct operations { ${slots...; ^^{}} };
                template <class T> static constexpr operations for_type{ ${entries...} };
                void *object = nullptr;
                const operations *table = nullptr;

              public:
                constexpr $adapter() noexcept = default;
                template <class T> static $adapter bind(T &instance) noexcept {
                    $adapter r;
                    r.object = const_cast<void *>(static_cast<const volatile void *>(std::addressof(instance)));
                    r.table = &for_type<T>;
                    return r;
                }
                explicit operator bool() const noexcept { return table != nullptr; }
                ${methods...; ^^{}}
            };
        });
    }
};
}

export namespace hoshino::reflection {
// Component storage additionally forbids indirection and inheritance, and permits empty tags.
enum class layout { object, component };
consteval bool padding_free(std::meta::info type, layout policy = layout::object) {
    using namespace std::meta;
    type = dealias(remove_cv(type));
    if (is_array_type(type)) return padding_free(remove_all_extents(type), policy);
    if (policy == layout::component) {
        if (is_pointer_type(type) || is_member_pointer_type(type) || is_reference_type(type) ||
            is_union_type(type) || !is_trivially_copyable_type(type)) return false;
        if (is_class_type(type) && !bases_of(type, access_context::unchecked()).empty()) return false;
        if (is_empty_type(type)) return true;
    }
    if (!is_class_type(type)) return true;
    if (!padding_of(type).empty()) return false;
    for (auto b : bases_of(type, access_context::unchecked())) {
        if (!padding_free(type_of(b), policy)) return false;
    }
    for (auto m : nonstatic_data_members_of(type, access_context::unchecked())) {
        if (is_bit_field(m) || !padding_free(type_of(m), policy)) return false;
    }
    return true;
}

struct packed {
    std::size_t bytes{}, align{};
    consteval void on_complete(std::meta::info cls) const {
        using namespace std::meta;
        if (!is_trivially_copyable_type(cls))
            reject("hoshino::packed: type must be trivially copyable", cls);
        if (!padding_free(cls))
            reject("hoshino::packed: type contains padding bytes", cls);
        if (bytes && size_of(cls) != bytes)
            reject("hoshino::packed: unexpected sizeof", cls);
        if (align && alignment_of(cls) != align)
            reject("hoshino::packed: unexpected alignof", cls);
    }
};

template <class T> constexpr bool all_finite(const T &v) noexcept {
    if constexpr (std::floating_point<T>)
        return std::isfinite(v);
    else if constexpr (std::is_array_v<T> || is_std_array(^^T)) {
        for (const auto &elem : v)
            if (!all_finite(elem)) return false;
        return true;
    } else if constexpr (std::is_class_v<T>) {
        bool ok = true;
        template for (constexpr auto b : std::meta::bases_of(^^T, std::meta::access_context::unprivileged()))
            ok &= all_finite(static_cast<const [:std::meta::type_of(b):] &>(v));
        template for (constexpr auto m : std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unprivileged()))
            ok &= all_finite(v.[:m:]);
        return ok;
    } else
        return true;
}
// Assigns each member of `from` to the member of `to` with the same name, for copying a decoded
// record into the object it describes. A member of `from` without a namesake is a compile error.
template <class To, class From> constexpr void assign_members(To &to, const From &from) noexcept {
    template for (constexpr auto f : std::meta::nonstatic_data_members_of(^^From, std::meta::access_context::unchecked())) {
        constexpr auto target = [] consteval {
            for (auto m : std::meta::nonstatic_data_members_of(^^To, std::meta::access_context::unchecked()))
                if (std::meta::identifier_of(m) == std::meta::identifier_of(f)) return m;
            throw "hoshino::reflection::assign_members: the target has no member of this name";
        }();
        to.[:target:] = from.[:f:];
    }
}
}
export namespace hoshino { using reflection::packed; }

export namespace hoshino::reflection {
consteval std::vector<std::meta::info> annotations_from(std::meta::info fn, std::meta::info tmpl) {
    using namespace std::meta;
    std::vector<info> found;
    for (auto a : annotations_of(fn))
        if (auto t = type_of(a); has_template_arguments(t) && template_of(t) == tmpl)
            found.push_back(a);
    return found;
}
struct callable_messages {
    std::string_view shape, arity, fixture;
};
consteval void check_signature(std::meta::info fn, std::meta::info rows, callable_messages errors) {
    using namespace std::meta;
    if (is_deleted(fn) || return_type_of(fn) != ^^void)
        reject(errors.shape, fn);
    auto params = parameters_of(fn);
    if (rows != info{}) {
        auto row = remove_cvref(rows);
        bool tuple = is_complete_type(substitute(^^std::tuple_size, {row}));
        const auto want = tuple ? extract<std::size_t>(substitute(^^std::tuple_size_v, {row})) : 1;
        if (params.size() != want) reject(errors.arity, fn);
        return;
    }
    if (params.empty()) return;
    auto t = type_of(params[0]);
    if (params.size() != 1 || !is_lvalue_reference_type(t) || is_const(remove_reference(t)) ||
        !is_class_type(remove_reference(t))) reject(errors.shape, fn);
    if (!is_default_constructible_type(remove_reference(t))) reject(errors.fixture, fn);
}
consteval bool skip_namespace(std::meta::info ns, std::meta::info runner, std::string_view generated) {
    using namespace std::meta;
    if (is_namespace_alias(ns) || ns == ^^std || ns == runner) return true;
    if (!has_identifier(ns)) return false;
    auto name = identifier_of(ns);
    return name == generated || name.starts_with("__") ||
           (name.size() > 1 && name[0] == '_' && name[1] >= 'A' && name[1] <= 'Z');
}
consteval std::string_view reporter_name(std::meta::info r) {
    using namespace std::meta;
    for (auto m : static_data_members_of(r, access_context::unprivileged()))
        if (has_identifier(m) && identifier_of(m) == "name")
            return extract<const std::string_view &>(m);
    reject("a reporter needs static constexpr std::string_view name", r);
}
template<class Row, class Fn> consteval void visit_row(const Row &row, Fn fn) {
    if constexpr (requires { std::tuple_size<Row>::value; }) {
        template for (constexpr auto i : std::views::iota(0uz, std::tuple_size_v<Row>))
            fn(i, std::get<i>(row));
    } else fn(0uz, row);
}
}

export namespace hoshino {
// Numeric bounds checked by validate(). Annotating a field adds it to the generated check.
struct bound {
    std::uint64_t low, high;
    bool power_of_two = false;
};
struct invalid_option {
    std::string_view field;
};
namespace detail {
template <class V> constexpr std::uint64_t bounded_value(const V &value) noexcept {
    if constexpr (std::is_enum_v<V>)
        return std::to_underlying(value);
    else if constexpr (requires { value.count(); })
        return value.count() < 0 ? ~std::uint64_t{} : static_cast<std::uint64_t>(value.count());
    else
        return static_cast<std::uint64_t>(value);
}
}
// Checks every [[=bound{...}]] field of T and names the first one that fails.
template <class T> constexpr std::expected<void, invalid_option> validate(const T &value) noexcept {
    template for (constexpr auto f : std::meta::members_with<bound>(^^T)) {
        constexpr auto limits = std::meta::annotation_of<bound>(f);
        if constexpr (limits.has_value()) {
            constexpr auto b = *limits;
            static_assert(b.low <= b.high, "a field bound needs low <= high");
            constexpr std::string_view name = std::define_static_string(std::meta::identifier_of(f));
            const auto v = detail::bounded_value(value.[:f:]);
            if (v < b.low || v > b.high || (b.power_of_two && !std::has_single_bit(v)))
                return std::unexpected(invalid_option{name});
        }
    }
    return {};
}
}
