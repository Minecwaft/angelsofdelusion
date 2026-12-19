export module norma:binary;
import std;
import hoshino;
import :limits;
import :error;

export namespace norma {
using bytes = std::span<const std::byte>;
using buffer = std::span<std::byte>;
struct [[=hoshino::packed{16, 8}]] byte_range {
    offset begin;
    size length;
    [[=hoshino::pure]] constexpr bool fits(size n) const noexcept { return begin <= n && length <= n - begin; }
    bool contains(byte_range r) const noexcept {
        return r.begin >= begin && byte_range{r.begin - begin, r.length}.fits(length);
    }
    bool intersects(byte_range r) const noexcept {
        return length && r.length && (begin <= r.begin ? r.begin - begin < length : begin - r.begin < r.length);
    }
};
static_assert(sizeof(byte_range) == 16);
// Field annotations and record checks are hoshino:binary's.
using big_endian = hoshino::big_endian;
using little_endian = hoshino::little_endian;
using dual_endian = hoshino::dual_endian;
struct on_disc {
    unsigned encoded_size;
    consteval void on_complete(std::meta::info cls) const { hoshino::check_record(cls, encoded_size, "Norma"); }
};
[[=hoshino::pure]] constexpr bool sum_fits(size a, size b) noexcept { return b <= ~size{} - a; }
inline result<size> bits(size word, unsigned start, unsigned width) noexcept {
    if (start >= 64 || width > 64 - start)
        return fail(error_code::out_of_bounds, operation::binary);
    return width == 64 ? word : (word >> start) & ((1ull << width) - 1);
}
inline std::string_view text_view(bytes b) noexcept {
    return {reinterpret_cast<const char *>(b.data()), b.size()};
}
inline bytes as_bytes(std::string_view s) noexcept {
    return {reinterpret_cast<const std::byte *>(s.data()), s.size()};
}
template <std::integral T> constexpr bool mirrors(bytes data) noexcept {
    return data.size() == 2 * sizeof(T) && hoshino::load_le<T>(data, 0) == hoshino::load_be<T>(data, sizeof(T));
}
// Bounds-checked reads of untrusted bytes: hoshino::byte_reader reporting located failures.
struct binary_errors {
    using error = failure;
    static failure make(hoshino::binary_error e, std::size_t at, std::uint64_t a = 0, std::uint64_t b = 0) noexcept {
        const auto code = match (e) -> error_code {
            case hoshino::binary_error::truncated => error_code::unexpected_eof;
            case hoshino::binary_error::no_room => error_code::insufficient_buffer;
            case hoshino::binary_error::out_of_bounds => error_code::out_of_bounds;
            case hoshino::binary_error::mismatch => error_code::inconsistent_metadata;
            case hoshino::binary_error::invalid_encoding => error_code::invalid_encoding;
            case hoshino::binary_error::overflow => error_code::integer_overflow;
            case hoshino::binary_error::invalid_argument => error_code::invalid_argument;
        };
        return failure{code, operation::binary, at, a, b};
    }
};
using cursor = hoshino::byte_reader<binary_errors>;
}
