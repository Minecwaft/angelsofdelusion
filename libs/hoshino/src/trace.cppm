export module hoshino:trace;
import std;
import :effects;
import :reflection;

export namespace hoshino {
enum class trace_level : std::uint8_t { trace, debug, info, warning, error };

// The annotation on every enumerator of a trace kind.
struct trace_info {
    trace_level level;
    std::string_view text;
    consteval trace_info(trace_level l, std::string_view t) : level(l), text(std::define_static_string(t), t.size()) {}
};
}

namespace hoshino::detail {
template <class K> consteval bool every_enumerator_has_trace_info() {
    using namespace std::meta;
    for (auto e : enumerators_of(^^K))
        if (annotations_of_with_type(e, ^^trace_info).size() != 1)
            return false;
    return true;
}

// The sink's on_trace, proven within trace_ref's trusted bound.
consteval bool check_sink(std::meta::info sink) {
    using namespace std::meta;
    bool found = false;
    for (info m : members_of(sink, access_context::unchecked()))
        if (is_function(m) && has_identifier(m) && identifier_of(m) == "on_trace") {
            effects::require(m, hot_effects | effect_class::leak,
                             "hoshino::trace_ref::bind: a trace sink operation must not allocate, do I/O, block, "
                             "throw, leak or make opaque calls (hand events to another thread): ");
            found = true;
        }
    if (!found)
        reflection::reject("hoshino::trace_ref::bind: the sink has no on_trace", sink);
    return true;
}
}

export namespace hoshino {
// An enumeration whose every enumerator carries one trace_info.
template <class K>
concept trace_kind = std::is_enum_v<K> && detail::every_enumerator_has_trace_info<K>();

template <trace_kind K> constexpr std::string_view message(K k) noexcept {
    template for (constexpr auto r : std::meta::enumerators_of(^^K)) {
        if (k == [:r:])
            return std::meta::annotation_of<trace_info>(r)->text;
    }
    return "unknown trace event";
}
template <trace_kind K> constexpr trace_level level_of(K k) noexcept {
    template for (constexpr auto r : std::meta::enumerators_of(^^K)) {
        if (k == [:r:])
            return std::meta::annotation_of<trace_info>(r)->level;
    }
    return trace_level::error;
}

// A library's trace record: trivially copyable, with a trace_kind `kind`.
template <class E>
concept trace_event = std::is_trivially_copyable_v<E> && requires(const E &e) {
    requires trace_kind<std::remove_cvref_t<decltype(e.kind)>>;
};

template <trace_event Event> class trace_ref {
    void *object = nullptr;
    void (*call)(void *, const Event &) noexcept = nullptr;

public:
    constexpr trace_ref() noexcept = default;
    // `sink` must outlive everything holding the reference.
    template <class T> static trace_ref bind(T &sink) noexcept {
        static_assert(detail::check_sink(^^T));
        static_assert(noexcept(sink.on_trace(std::declval<const Event &>())), "trace sink operations must be noexcept");
        trace_ref r;
        r.object = std::addressof(sink);
        r.call = +[](void *self, const Event &event) noexcept { static_cast<T *>(self)->on_trace(event); };
        return r;
    }
    inline explicit operator bool() const noexcept { return call != nullptr; }

    [[=std::meta::effects::trusted,
      =std::meta::effects::performs{std::meta::effect_class::fence | std::meta::effect_class::diagnostic}]]
    inline void on_trace(const Event &event) const noexcept {
        if (call != nullptr)
            call(object, event);
    }
};
}
