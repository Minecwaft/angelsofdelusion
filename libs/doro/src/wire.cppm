export module doro:wire;
import hoshino;
import std;
import :api;

export namespace doro::detail {
template <std::size_t N> using text = hoshino::fixed_string<N>;
}

namespace doro::detail {
inline constexpr auto dynamic_size = std::numeric_limits<std::size_t>::max();

struct output {
    char *data;
    std::size_t capacity, used;
    std::function_ref<void(output &)> emit;
    // Stream decoded fields directly into the batch, flushing through emit at capacity.
    void put(char c) { character(c); }
    void put(std::string_view s) { append(s); }
    [[gnu::always_inline]] inline void append(std::string_view s) {
        if (s.size() <= capacity - used) [[likely]] {
            if (!s.empty())
                std::memcpy(data + used, s.data(), s.size());
            used += s.size();
        } else
            append_chunks(s);
    }
    // emit hands the batch to the sinks and resets `used`. It never reaches a producer lease.
    inline void character(char c) {
        if (used == capacity)
            [[=std::meta::effects::accounted{
                std::meta::effects::performs{std::meta::effect_class::io | std::meta::effect_class::blocking |
                                             std::meta::effect_class::fence} +
                std::meta::effects::reads_param{0} + std::meta::effects::writes_param{0}}]]
            emit(*this);
        data[used++] = c;
    }
    inline void append_chunks(std::string_view s) {
        while (!s.empty()) {
            if (used == capacity)
                [[=std::meta::effects::accounted{
                    std::meta::effects::performs{std::meta::effect_class::io | std::meta::effect_class::blocking |
                                                 std::meta::effect_class::fence} +
                    std::meta::effects::reads_param{0} + std::meta::effects::writes_param{0}}]]
                emit(*this);
            auto n = std::min(capacity - used, s.size());
            std::memcpy(data + used, s.data(), n);
            used += n;
            s.remove_prefix(n);
        }
    }
};
// Decodes one record's payload for its renderer. Reads are checked against the record, so a
// corrupt ring renders empty values instead of reading past the record.
struct reader {
    hoshino::byte_reader<> in;
    inline explicit reader(std::span<const std::byte> payload) noexcept : in(payload) {}
    template <class T> T scalar() noexcept { return in.template take<T>().value_or(T{}); }
    inline std::string_view string() noexcept {
        const auto n = scalar<std::size_t>();
        const auto b = in.read_bytes(n).value_or(std::span<const std::byte>{});
        return {reinterpret_cast<const char *>(b.data()), b.size()};
    }
};
struct site {
    level severity;
    const char *file;
    unsigned line;
    std::size_t fixed_payload; // dynamic_size: a size_t payload length follows the header
    bool (*render)(output &, reader &); // false: a rich field rejected its runtime arguments
};
// Bits 0–22 hold the site address modulo 2^23, bit 23 selects QPC, and bits 24–63 hold the low timestamp.
// The writer recovers high bits from the site range and the matching clock.
enum class stamp_source { tsc, qpc };
struct header {
    std::uint64_t bits;
};
inline constexpr unsigned stamp_shift = 24;
inline constexpr std::uint64_t site_mask = (std::uint64_t{1} << 23) - 1, qpc_flag = std::uint64_t{1} << 23;
constexpr std::uint64_t rebase_stamp(std::uint64_t now, std::uint64_t bits) noexcept {
    const auto delta = static_cast<std::int64_t>((bits >> stamp_shift << stamp_shift) - (now << stamp_shift));
    return now + static_cast<std::uint64_t>(delta >> stamp_shift);
}
static_assert(rebase_stamp(1000, 990ull << stamp_shift) == 990);
static_assert(rebase_stamp(1000, 1010ull << stamp_shift) == 1010); // a stamp read just after `now`
// Across a 40-bit wrap in both directions.
static_assert(rebase_stamp((1ull << 40) + 5, ((1ull << 40) - 3) << stamp_shift) == (1ull << 40) - 3);
static_assert(rebase_stamp((1ull << 40) - 3, 5ull << stamp_shift) == (1ull << 40) + 5);
static_assert(rebase_stamp(0xab00'0000'0123ull, (0xffff'ffff'ffull << stamp_shift) | qpc_flag | 77) ==
              0xaaff'ffff'ffffull);

enum class kind { scalar, enumeration, string, duration, array, record, unsupported };
template <class T> inline constexpr bool chrono_duration = false;
template <class R, class P> inline constexpr bool chrono_duration<std::chrono::duration<R, P>> = std::is_arithmetic_v<R>;
template <class T> inline constexpr bool std_array = hoshino::reflection::is_std_array(^^T);
template <class T>
inline constexpr bool byte_char =
    std::same_as<std::remove_cv_t<T>, char> || std::same_as<std::remove_cv_t<T>, char8_t>;
template <class T> consteval kind category() {
    if constexpr (std::is_volatile_v<T>)
        return kind::unsupported;
    else if constexpr (std::is_arithmetic_v<T>)
        return kind::scalar;
    else if constexpr (std::is_enum_v<T>)
        return kind::enumeration;
    else if constexpr (std::same_as<T, std::string> || std::same_as<T, std::string_view> ||
                       std::same_as<T, std::u8string> || std::same_as<T, std::u8string_view> ||
                       (std::is_bounded_array_v<T> && byte_char<std::remove_extent_t<T>>))
        return kind::string;
    else if constexpr (chrono_duration<std::remove_cv_t<T>>)
        return kind::duration;
    else if constexpr (std::is_bounded_array_v<T> || std_array<T>)
        return kind::array;
    else if constexpr (std::is_aggregate_v<T> && std::is_class_v<T>)
        return kind::record;
    else
        return kind::unsupported;
}
template <class T> consteval std::size_t extent() {
    if constexpr (std_array<T>)
        return std::tuple_size_v<T>;
    else
        return std::extent_v<T>;
}
// Bases and named members in declaration order, the order the codec encodes them.
template <class T> constexpr auto subobjects() {
    return std::define_static_array(
        std::meta::subobjects_of(^^T, std::meta::access_context::unprivileged()));
}
// Cache the first invalid field with its relative path. A valid record never
// needs a string for each field at every logging site.
struct layout {
    std::size_t fixed{}, strings{};
    const char *problem{}, *path = "";
    constexpr layout operator+(layout r) const {
        if (problem) return *this;
        if (r.problem) return r;
        return {fixed + r.fixed, strings + r.strings};
    }
    consteval layout prefix(std::string name) const {
        return {.problem = problem, .path = std::define_static_string(name + path)};
    }
};
template <class T> consteval layout wire_layout() {
    return match constexpr (category<T>()) -> layout {
        case kind::string => layout{sizeof(std::size_t), 1};
        case kind::scalar or kind::enumeration or kind::duration => layout{sizeof(T), 0};
        case kind::unsupported => layout{.problem = "unsupported doro field "};
        case kind::array => do {
            constexpr auto item = wire_layout<std::ranges::range_value_t<T>>();
            if constexpr (item.problem) do_return item.prefix("[]");
            do_return layout{extent<T>() * item.fixed, extent<T>() * item.strings};
        };
        case kind::record => do {
            layout result;
            template for (constexpr auto s : subobjects<T>()) {
                if constexpr (!std::meta::is_base(s) && !std::meta::has_identifier(s))
                    do_return layout{.problem = "unnamed doro field in "};
                else {
                    using S = [:std::meta::remove_const(std::meta::type_of(s)):];
                    constexpr auto item = wire_layout<S>();
                    if constexpr (item.problem) {
                        constexpr auto name = std::meta::is_base(s) ? std::meta::display_string_of(^^S)
                                                                    : std::meta::identifier_of(s);
                        do_return item.prefix("." + std::string(name));
                    }
                    result = result + item;
                }
            }
            do_return result;
        };
    };
}
struct span_bytes {
    const void *data;
    std::size_t size;
};
template <class T> span_bytes bytes_of(const T &value) noexcept {
    if constexpr (std::is_array_v<T>) {
        auto n = std::extent_v<T>;
        if (const auto *end = std::memchr(value, 0, n))
            n = static_cast<const std::byte *>(end) - reinterpret_cast<const std::byte *>(value);
        return {value, n};
    } else
        return {value.data(), value.size()};
}
}

template <> struct std::alternative_traits<doro::detail::header> {
    static constexpr std::alternative_info alternatives[]{^^unsigned long long, ^^unsigned long long};
    static constexpr bool has_residual_states = false;
    static constexpr doro::detail::stamp_source index(doro::detail::header h) noexcept {
        using namespace doro::detail;
        return h.bits & qpc_flag ? stamp_source::qpc : stamp_source::tsc;
    }
    template <doro::detail::stamp_source, class Self> static constexpr std::uint64_t get(Self &&h) noexcept {
        return h.bits;
    }
};
