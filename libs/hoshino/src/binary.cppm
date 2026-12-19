export module hoshino:binary;
import std;
import :result;
import :effects;
import :hash;
import :memory;
import :containers;
import :reflection;

export namespace hoshino {
struct big_endian {};
struct little_endian {};
struct dual_endian {}; // both orders back to back (ISO 9660); they must agree
// Places a member `offset` bytes after the start of its record, for formats with gaps or fields
// out of declaration order. A member without it follows the previous one. Readers only.
struct at {
    std::size_t offset;
};

enum class binary_error : std::uint8_t {
    truncated,        // fewer bytes than the read needs
    no_room,          // the output cannot hold the write
    out_of_bounds,    // an offset or table element outside the input
    mismatch,         // dual-endian halves disagree
    invalid_encoding, // malformed text or framing
    overflow,         // an offset or size computation overflowed
    invalid_argument, // a zero stride or similar caller error
};
struct binary_errors {
    using error = std::error_code;
    static std::error_code make(binary_error e, std::size_t, std::uint64_t = 0, std::uint64_t = 0) noexcept {
        return std::make_error_code(match (e) -> std::errc {
            case binary_error::truncated => std::errc::message_size;
            case binary_error::no_room => std::errc::no_buffer_space;
            case binary_error::out_of_bounds => std::errc::result_out_of_range;
            case binary_error::mismatch or binary_error::invalid_encoding => std::errc::illegal_byte_sequence;
            case binary_error::overflow => std::errc::value_too_large;
            case binary_error::invalid_argument => std::errc::invalid_argument;
        });
    }
};
template <class P>
concept binary_error_policy = requires(binary_error e, std::size_t at, std::uint64_t v) {
    typename P::error;
    { P::make(e, at, v, v) } noexcept -> std::convertible_to<typename P::error>;
};

namespace binary_detail {
template <class T> constexpr T load(const std::byte *p) noexcept {
    std::array<std::byte, sizeof(T)> field{};
    std::memcpy(field.data(), p, sizeof(T));
    return std::bit_cast<T>(field);
}
template <class T> constexpr void store(std::byte *p, const T &value) noexcept {
    const auto field = std::bit_cast<std::array<std::byte, sizeof(T)>>(value);
    std::memcpy(p, field.data(), sizeof(T));
}
template <class T> constexpr T swap_if(T v, bool big) noexcept {
    if constexpr (std::is_enum_v<T>) return T(swap_if(std::to_underlying(v), big));
    else if constexpr (sizeof(T) == 1) return v;
    else return big ? std::byteswap(v) : v;
}
consteval bool has(std::meta::info member, std::meta::info annotation) {
    return !std::meta::annotations_of_with_type(member, annotation).empty();
}
// An annotation on a declaration of several members places each of them at the same offset.
consteval bool distinct_offsets(std::meta::info type) {
    std::vector<std::size_t> seen;
    for (auto m : std::meta::nonstatic_data_members_of(type, std::meta::access_context::unchecked()))
        if (auto place = std::meta::annotation_of<at>(m)) {
            if (std::ranges::contains(seen, place->offset)) return false;
            seen.push_back(place->offset);
        }
    return true;
}
}

// Unchecked loads from an extent the caller has already validated.
template <class T> requires std::is_trivially_copyable_v<T>
constexpr T load_le(std::span<const std::byte> data, std::size_t pos) noexcept
    pre(pos <= data.size() && sizeof(T) <= data.size() - pos) {
    static_assert(std::endian::native == std::endian::little);
    return binary_detail::load<T>(data.data() + pos);
}
template <class T> requires(std::is_integral_v<T> || std::is_enum_v<T>)
constexpr T load_be(std::span<const std::byte> data, std::size_t pos) noexcept
    pre(pos <= data.size() && sizeof(T) <= data.size() - pos) {
    return binary_detail::swap_if(binary_detail::load<T>(data.data() + pos), true);
}

// Encoded size of an endian-annotated record: dual-endian fields count twice.
template <class T> consteval std::size_t encoded_size() {
    using namespace std::meta;
    std::size_t total = 0;
    for (auto m : nonstatic_data_members_of(^^T, access_context::unchecked()))
        total += size_of(type_of(m)) * (binary_detail::has(m, ^^dual_endian) ? 2 : 1);
    return total;
}
consteval void check_record(std::meta::info cls, std::size_t expected, std::string_view who = {}) {
    using namespace std::meta;
    const std::string family = who.empty() ? std::string{} : std::string(who) + " ";
    std::size_t total = 0;
    for (auto m : nonstatic_data_members_of(cls, access_context::unchecked())) {
        auto t = dealias(type_of(m));
        const auto marks = annotations_of_with_type(m, ^^big_endian).size() +
                           annotations_of_with_type(m, ^^little_endian).size() +
                           annotations_of_with_type(m, ^^dual_endian).size();
        if (marks > 1) reflection::reject("conflicting " + family + "endian annotations", m);
        auto element = is_array_type(t) ? dealias(remove_all_extents(t)) : t;
        if (is_pointer_type(element) || is_reference_type(element))
            reflection::reject(family + "pointer or reference field", m);
        if (is_bit_field(m) || !(is_integral_type(element) || is_enum_type(element)) || element == ^^bool ||
            remove_cv(element) != element)
            reflection::reject("unsupported " + family + "field type", m);
        total += size_of(t) * (binary_detail::has(m, ^^dual_endian) ? 2 : 1);
    }
    if (!is_trivially_copyable_type(cls) || !is_aggregate_type(cls) || is_union_type(cls) ||
        !bases_of(cls, access_context::unchecked()).empty() || total != expected)
        reflection::reject("incorrect " + family + "encoded size or layout", cls);
}

template <binary_error_policy Policy = binary_errors> class byte_reader {
public:
    using error = typename Policy::error;
    template <class T> using outcome = std::expected<T, error>;

    constexpr byte_reader() noexcept = default;
    constexpr explicit byte_reader(std::span<const std::byte> in) noexcept : in_(in) {}

    constexpr std::size_t position() const noexcept { return pos_; }
    constexpr std::size_t remaining() const noexcept { return in_.size() - pos_; }
    constexpr std::span<const std::byte> rest() const noexcept { return in_.subspan(pos_); }
    constexpr std::span<const std::byte> input() const noexcept { return in_; }

    constexpr outcome<void> seek(std::size_t p) noexcept {
        if (p > in_.size()) return fail(binary_error::out_of_bounds, p);
        pos_ = p;
        return {};
    }
    constexpr outcome<void> advance(std::int64_t n) noexcept {
        if (n < 0) {
            const auto back = std::uint64_t(0) - std::uint64_t(n);
            if (back > pos_) return fail(binary_error::overflow, pos_);
            pos_ -= back;
            return {};
        }
        if (std::uint64_t(n) > remaining()) return fail(binary_error::out_of_bounds, pos_);
        pos_ += std::size_t(n);
        return {};
    }
    constexpr outcome<std::span<const std::byte>> read_bytes(std::size_t n) noexcept {
        if (n > remaining()) return fail(binary_error::truncated, pos_, n, remaining());
        auto out = in_.subspan(pos_, n);
        pos_ += n;
        return out;
    }
    // Out-parameter forms compose inside conditions (`!r.read(h) || h.magic != ...`).
    constexpr outcome<void> read_bytes(std::size_t n, std::span<const std::byte> &out) noexcept {
        out = read_bytes(n)??;
        return {};
    }
    template <class T> requires std::is_trivially_copyable_v<T>
    constexpr outcome<void> read(T &out) noexcept {
        if (sizeof(T) > remaining()) return fail(binary_error::truncated, pos_, sizeof(T), remaining());
        out = binary_detail::load<T>(in_.data() + pos_);
        pos_ += sizeof(T);
        return {};
    }
    template <class T> requires std::is_trivially_copyable_v<T>
    constexpr outcome<T> take() noexcept {
        T value;
        read(value)??;
        return value;
    }
    template <class T> requires(std::is_integral_v<T> || std::is_enum_v<T>)
    constexpr outcome<T> read_le() noexcept {
        static_assert(std::endian::native == std::endian::little);
        return take<T>();
    }
    template <class T> requires(std::is_integral_v<T> || std::is_enum_v<T>)
    constexpr outcome<T> read_be() noexcept {
        return binary_detail::swap_if(take<T>()??, true);
    }
    // Both byte orders back to back; consumes them only when they agree.
    template <class T> requires(std::is_integral_v<T> || std::is_enum_v<T>)
    constexpr outcome<T> dual() noexcept {
        auto next = *this;
        const T a = next.template read_le<T>()??;
        const T b = next.template read_be<T>()??;
        if (a != b) return fail(binary_error::mismatch, pos_, std::uint64_t(a), std::uint64_t(b));
        *this = next;
        return a;
    }
    constexpr outcome<std::span<const std::byte>> read_table(std::size_t count, std::size_t stride) noexcept {
        if (stride && count > ~std::size_t{} / stride) return fail(binary_error::overflow, pos_);
        return read_bytes(count * stride);
    }
    // Element `index` of a table of `stride`-byte rows starting at the position (not consumed).
    constexpr outcome<std::span<const std::byte>> element(std::size_t index, std::size_t stride) const noexcept {
        if (!stride) return fail(binary_error::invalid_argument, pos_);
        if (index > ~std::size_t{} / stride) return fail(binary_error::overflow, pos_);
        const auto start = index * stride;
        if (start > remaining() || stride > remaining() - start) return fail(binary_error::out_of_bounds, pos_);
        return in_.subspan(pos_ + start, stride);
    }
    // A space- (or `pad`-) padded fixed-width text field.
    constexpr outcome<std::string_view> fixed(std::size_t n, char pad = ' ') noexcept {
        auto b = read_bytes(n)??;
        std::string_view s(reinterpret_cast<const char *>(b.data()), b.size());
        while (!s.empty() && s.back() == pad) s.remove_suffix(1);
        return s;
    }
    // A NUL-terminated string within the next `n` bytes; consumes the terminator.
    constexpr outcome<std::string_view> terminated(std::size_t n) noexcept {
        auto window = in_.subspan(pos_, std::min(n, remaining()));
        std::string_view s(reinterpret_cast<const char *>(window.data()), window.size());
        const auto end = s.find(char{});
        if (end == s.npos) return fail(binary_error::invalid_encoding, pos_);
        pos_ += end + 1;
        return s.substr(0, end);
    }
    template <class T> constexpr outcome<T> record() noexcept {
        static_assert(binary_detail::distinct_offsets(^^T),
                      "hoshino::byte_reader::record: two members share an `at` offset (one annotation on a multi-member declaration?)");
        T value{};
        auto c = *this;
        const auto start = pos_;
        template for (constexpr auto f : std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::current())) {
            constexpr bool big = binary_detail::has(f, ^^big_endian);
            constexpr bool dual = binary_detail::has(f, ^^dual_endian);
            constexpr auto place = std::meta::annotation_of<at>(f);
            if constexpr (place.has_value()) c.seek(start + place->offset)??;
            c.template field<big, dual>(value.[:f:])??;
        }
        *this = c;
        return value;
    }

private:
    template <bool Big, bool Dual, class F> constexpr outcome<void> field(F &dst) noexcept {
        if constexpr (std::is_array_v<F>) {
            for (auto &e : dst) field<Big, Dual>(e)??;
        } else if constexpr (!std::is_integral_v<F> && !std::is_enum_v<F>) {
            static_assert(!Big && !Dual, "hoshino::byte_reader::record: only integral members take an endian annotation");
            dst = take<F>()??;
        } else if constexpr (Dual)
            dst = dual<F>()??;
        else if constexpr (Big)
            dst = read_be<F>()??;
        else
            dst = read_le<F>()??;
        return {};
    }
    constexpr std::unexpected<error> fail(binary_error e, std::size_t at, std::uint64_t a = 0, std::uint64_t b = 0) const noexcept {
        return std::unexpected(Policy::make(e, at, a, b));
    }
    std::span<const std::byte> in_;
    std::size_t pos_ = 0;
};

// Appends to a caller-owned buffer and never allocates.
template <binary_error_policy Policy = binary_errors> class byte_writer {
public:
    using error = typename Policy::error;
    template <class T> using outcome = std::expected<T, error>;

    constexpr byte_writer() noexcept = default;
    constexpr explicit byte_writer(std::span<std::byte> out) noexcept : out_(out) {}

    template <class T> requires std::is_trivially_copyable_v<T>
    constexpr outcome<void> put(const T &value) noexcept {
        if (sizeof(T) > remaining()) return fail(binary_error::no_room, sizeof(T));
        binary_detail::store(out_.data() + pos_, value);
        pos_ += sizeof(T);
        return {};
    }
    template <class T> requires(std::is_integral_v<T> || std::is_enum_v<T>)
    constexpr outcome<void> put_le(T value) noexcept { return put(value); }
    template <class T> requires(std::is_integral_v<T> || std::is_enum_v<T>)
    constexpr outcome<void> put_be(T value) noexcept { return put(binary_detail::swap_if(value, true)); }
    constexpr outcome<void> put_bytes(std::span<const std::byte> bytes) noexcept {
        if (bytes.size() > remaining()) return fail(binary_error::no_room, bytes.size());
        if consteval {
            if (!bytes.empty()) std::memcpy(out_.data() + pos_, bytes.data(), bytes.size());
        } else {
            copy_bytes_avx512(out_.data() + pos_, bytes.data(), bytes.size());
        }
        pos_ += bytes.size();
        return {};
    }
    // Reserves `n` bytes to fill later (a header written after its body).
    constexpr outcome<std::span<std::byte>> reserve(std::size_t n) noexcept {
        if (n > remaining()) return fail(binary_error::no_room, n);
        auto s = out_.subspan(pos_, n);
        pos_ += n;
        return s;
    }
    template <class T> constexpr outcome<void> record(const T &value) noexcept {
        auto c = *this;
        template for (constexpr auto f : std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::current())) {
            static_assert(!binary_detail::has(f, ^^at), "hoshino::byte_writer::record: `at` offsets are read-only");
            constexpr bool big = binary_detail::has(f, ^^big_endian);
            constexpr bool dual = binary_detail::has(f, ^^dual_endian);
            c.template field<big, dual>(value.[:f:])??;
        }
        *this = c;
        return {};
    }

    constexpr std::size_t size() const noexcept { return pos_; }
    constexpr std::size_t remaining() const noexcept { return out_.size() - pos_; }
    constexpr std::span<std::byte> written() const noexcept { return out_.first(pos_); }

private:
    template <bool Big, bool Dual, class F> constexpr outcome<void> field(const F &v) noexcept {
        if constexpr (std::is_array_v<F>) {
            for (auto &e : v) field<Big, Dual>(e)??;
        } else if constexpr (Dual) {
            put_le(v)??;
            put_be(v)??;
        } else if constexpr (Big)
            put_be(v)??;
        else
            put_le(v)??;
        return {};
    }
    constexpr std::unexpected<error> fail(binary_error e, std::size_t want) const noexcept {
        return std::unexpected(Policy::make(e, pos_, want, remaining()));
    }
    std::span<std::byte> out_;
    std::size_t pos_ = 0;
};

struct wire_policy {
    std::meta::info marker{};         // class annotation type that admits a nested record
    bool allow_bool = false;          // bool has invalid bit patterns
    bool allow_float = true;
    bool allow_bases = false;
    bool allow_padding = false;       // padding bytes leak stack contents and break hashing
    bool require_marker = true;       // nested classes need `marker` (std::array, bitset and handle pass)
    bool allow_empty = false;         // empty tag types
    std::meta::info forbidden{};      // a type rejected anywhere inside (reisa: entity in durable data)
};
struct wire_record;
// What a type violates, so callers can word diagnostics in their own terms.
enum class wire_fault { none, pointer, boolean, floating, unsupported, union_type, unmarked, not_trivial, base, bit_field, padding, forbidden };
struct wire_finding {
    wire_fault fault = wire_fault::none;
    std::string why;
    constexpr explicit operator bool() const noexcept { return fault != wire_fault::none; }
};
// GCC exposes explicit padding as byte arrays named after their byte offset.
// Require the byte type too, so this never exempts a pointer or other unsafe field.
consteval bool reserved_gap(std::meta::info member) {
    using namespace std::meta;
    const auto t = dealias(type_of(member));
    return has_identifier(member) && identifier_of(member).starts_with("__reserved_") &&
           is_array_type(t) && dealias(remove_extent(t)) == ^^std::byte;
}
consteval wire_finding wire_check(std::meta::info type, const wire_policy &policy);
namespace binary_detail {
consteval bool exempt_template(std::meta::info type) {
    using namespace std::meta;
    if (!is_class_type(type) || !has_template_arguments(type)) return false;
    const auto t = template_of(type);
    return t == ^^hoshino::bitset || t == ^^hoshino::handle;
}
}
consteval wire_finding wire_check(std::meta::info type, const wire_policy &policy) {
    using namespace std::meta;
    using enum wire_fault;
    type = dealias(remove_cv(type));
    if (is_array_type(type)) return wire_check(remove_all_extents(type), policy);
    if (policy.forbidden != info{} && type == dealias(policy.forbidden))
        return {forbidden, std::string(display_string_of(type)) + " is not allowed here"};
    if (is_pointer_type(type) || is_member_pointer_type(type) || is_reference_type(type))
        return {pointer, "pointers and references cannot cross the wire"};
    if (type == ^^bool) return policy.allow_bool ? wire_finding{} : wire_finding{boolean, "bool has invalid bit patterns; use std::uint8_t"};
    if (is_floating_point_type(type)) return policy.allow_float ? wire_finding{} : wire_finding{floating, "floating-point fields are not allowed"};
    if (is_arithmetic_type(type) || is_enum_type(type) || type == ^^std::byte) return {};
    if (reflection::is_std_array(type)) return wire_check(template_arguments_of(type)[0], policy);
    if (binary_detail::exempt_template(type)) return {};
    if (!is_class_type(type)) return {unsupported, std::string("unsupported type ") + std::string(display_string_of(type))};
    if (is_union_type(type)) return {union_type, "unions have no canonical byte image"};
    if (policy.allow_empty && is_empty_type(type)) return {};
    if (policy.require_marker && annotations_of_with_type(type, ^^wire_record).empty() &&
        (policy.marker == info{} || annotations_of_with_type(type, policy.marker).empty()))
        return {unmarked, std::string("member type ") + std::string(display_string_of(type)) + " is not a [[=" +
               (policy.marker == info{} ? std::string("annotated")
                                         // Drop the module attachment GCC appends ("sunna::wire@sunna").
                                         : std::string(display_string_of(policy.marker)).substr(
                                               0, display_string_of(policy.marker).find('@'))) +
               "]] type, an arithmetic type, an enum or an array of them"};
    if (!is_trivially_copyable_type(type)) return {not_trivial, "the type is not trivially copyable"};
    if (!policy.allow_bases && !bases_of(type, access_context::unchecked()).empty())
        return {base, "base classes are not allowed"};
    for (auto b : bases_of(type, access_context::unchecked()))
        if (auto found = wire_check(type_of(b), policy)) return found;
    for (auto m : nonstatic_data_members_of(type, access_context::unchecked())) {
        if (reserved_gap(m)) continue;
        if (is_bit_field(m)) return {bit_field, "bit-fields have no portable byte image"};
        if (auto found = wire_check(type_of(m), policy)) return found;
    }
    if (!policy.allow_padding && !reflection::padding_free(type)) return {padding, "the type has padding bytes"};
    return {};
}
// The finding's message, empty when `type` satisfies `policy`.
consteval std::string wire_violation(std::meta::info type, const wire_policy &policy) {
    return wire_check(type, policy).why;
}
consteval void require_wire(std::meta::info cls, const wire_policy &policy, std::string_view who) {
    using namespace std::meta;
    if (!is_trivially_copyable_type(cls))
        reflection::reject(std::string(who) + ": the type must be trivially copyable", cls);
    if (!policy.allow_bases && !bases_of(cls, access_context::unchecked()).empty())
        reflection::reject(std::string(who) + ": base classes are not allowed", cls);
    for (auto b : bases_of(cls, access_context::unchecked()))
        if (auto why = wire_violation(type_of(b), policy); !why.empty())
            reflection::reject(std::string(who) + ": " + why, b);
    for (auto m : nonstatic_data_members_of(cls, access_context::unchecked())) {
        if (reserved_gap(m)) continue;
        if (is_bit_field(m)) reflection::reject(std::string(who) + ": bit-fields are not allowed", m);
        if (auto why = wire_violation(type_of(m), policy); !why.empty())
            reflection::reject(std::string(who) + ": " + why, m);
    }
    if (!policy.allow_padding && !reflection::padding_free(cls))
        reflection::reject(std::string(who) + ": the type has padding bytes; add explicit reserved members", cls);
}

struct wire_record {
    consteval void on_complete(std::meta::info cls) const {
        require_wire(cls, {.marker = ^^wire_record}, "[[=hoshino::wire_record]]");
    }
};

// A structural FNV-1a 64 fold of names, sizes, offsets and enumerators: two types with the same
// fingerprint have the same encoding and meaning, as far as names can tell. Compile-time only.
template <class E> constexpr std::uint64_t enum_fingerprint = [] consteval {
    fnv64 f;
    template for (constexpr auto e : std::meta::enumerators_of(^^E)) {
        f.add(std::meta::identifier_of(e));
        f.add(static_cast<std::uint64_t>(std::to_underlying([:e:])));
    }
    return f.h;
}();
consteval void fold_type(fnv64 &f, std::meta::info type) {
    using namespace std::meta;
    type = dealias(remove_cv(type));
    f.add(size_of(type));
    if (is_array_type(type)) {
        f.add(extent(type));
        fold_type(f, remove_extent(type));
    } else if (is_arithmetic_type(type)) {
        f.add(std::uint64_t{is_floating_point_type(type)} << 1 | std::uint64_t{is_signed_type(type)});
    } else if (is_enum_type(type)) {
        f.add(has_identifier(type) ? identifier_of(type) : display_string_of(type));
        fold_type(f, underlying_type(type));
        // Enumerators come through a substituted variable template: the type is only a reflection.
        f.add(extract<std::uint64_t>(substitute(^^enum_fingerprint, {type})));
    } else if (reflection::is_std_array(type)) {
        f.add(tuple_size(type)); // empty arrays still occupy storage
        fold_type(f, template_arguments_of(type)[0]);
    } else {
        f.add(has_identifier(type) ? identifier_of(type) : display_string_of(type));
        for (auto b : bases_of(type, access_context::unchecked())) fold_type(f, type_of(b));
        for (auto m : nonstatic_data_members_of(type, access_context::unchecked())) {
            f.add(identifier_of(m));
            f.add(static_cast<std::uint64_t>(offset_of(m).bytes));
            fold_type(f, type_of(m));
        }
    }
}
consteval std::uint64_t fingerprint_of(std::meta::info type) {
    fnv64 f;
    fold_type(f, type);
    return f.h;
}
template <class... T> inline constexpr std::uint64_t type_fingerprint = [] consteval {
    fnv64 f;
    (fold_type(f, ^^T), ...);
    return f.h;
}();

struct [[=reflection::packed{16, 8}]] envelope_header {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint16_t header_bytes; // sizeof(envelope_header); lets a later revision grow the header
    std::uint64_t payload_bytes;
};
struct opened_envelope {
    std::uint16_t version;
    std::span<const std::byte> payload;
};
template <std::uint32_t Magic, std::uint16_t Version, bool Checked = true> struct envelope {
    static_assert(Version > 0);
    static constexpr std::uint32_t magic = Magic;
    static constexpr std::uint16_t version = Version;
    static constexpr std::size_t trailer = Checked ? sizeof(hash128) : 0;
    static constexpr std::size_t overhead = sizeof(envelope_header) + trailer;
    static constexpr std::size_t size_for(std::size_t payload) noexcept { return overhead + payload; }

    // The payload region of `out` (sized size_for(n)); fill it, then call seal(out).
    static std::span<std::byte> payload_of(std::span<std::byte> out) noexcept pre(out.size() >= overhead) {
        return out.subspan(sizeof(envelope_header), out.size() - overhead);
    }
    static void seal(std::span<std::byte> out) noexcept pre(out.size() >= overhead) {
        const envelope_header h{Magic, Version, std::uint16_t(sizeof(envelope_header)), out.size() - overhead};
        std::memcpy(out.data(), &h, sizeof h);
        if constexpr (Checked) {
            const auto digest = state_hash128(out.first(out.size() - trailer));
            std::memcpy(out.data() + out.size() - trailer, &digest, sizeof digest);
        }
    }
    // Frames `payload` into `out`; returns the bytes written.
    static result<std::span<std::byte>> write(std::span<std::byte> out, std::span<const std::byte> payload) noexcept {
        if (out.size() < size_for(payload.size()))
            return std::unexpected(std::make_error_code(std::errc::no_buffer_space));
        auto image = out.first(size_for(payload.size()));
        std::ranges::copy(payload, payload_of(image).begin());
        seal(image);
        return image;
    }
    static bool recognizes(std::span<const std::byte> in) noexcept {
        if (in.size() < sizeof(envelope_header)) return false;
        std::uint32_t m;
        std::memcpy(&m, in.data(), sizeof m);
        return m == Magic;
    }
    static result<opened_envelope> open(std::span<const std::byte> in) noexcept {
        auto bad = [](std::errc e) { return std::unexpected(std::make_error_code(e)); };
        if (in.size() < overhead) return bad(std::errc::message_size);
        envelope_header h;
        std::memcpy(&h, in.data(), sizeof h);
        if (h.magic != Magic || h.header_bytes < sizeof h || h.header_bytes > in.size() - trailer)
            return bad(std::errc::invalid_argument);
        if (!h.version || h.version > Version) return bad(std::errc::not_supported);
        if (h.payload_bytes != in.size() - h.header_bytes - trailer) return bad(std::errc::message_size);
        if constexpr (Checked) {
            const auto digest = state_hash128(in.first(in.size() - trailer));
            if (std::memcmp(&digest, in.data() + in.size() - trailer, sizeof digest) != 0)
                return bad(std::errc::illegal_byte_sequence);
        }
        return opened_envelope{h.version, in.subspan(h.header_bytes, std::size_t(h.payload_bytes))};
    }
};
}
