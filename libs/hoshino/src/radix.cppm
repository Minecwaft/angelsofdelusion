// Caller scratch must fit the input.
export module hoshino:radix;
import :result;
import std;
import :effects;

export namespace hoshino {
enum class radix_error { capacity_exhausted, scratch_too_small, scratch_overlaps };
template <unsigned KeyBits, class T, class KeyOf>
[[=hoshino::hot]] inline result<void, radix_error> radix_sort(std::span<T> values, std::span<T> scratch, KeyOf key_of) noexcept {
    using Key = std::invoke_result_t<KeyOf &, const T &>;
    static_assert(std::is_unsigned_v<Key> && KeyBits > 0 && KeyBits <= std::numeric_limits<Key>::digits);
    static_assert(std::is_trivially_copyable_v<T>);
    constexpr unsigned passes = (KeyBits + 7) / 8;
    const std::size_t n = values.size();
    if (n > std::numeric_limits<std::uint32_t>::max()) return std::unexpected(radix_error::capacity_exhausted);
    if (scratch.size() < n) return std::unexpected(radix_error::scratch_too_small);
    const std::less<T *> before;
    if (n && before(values.data(), scratch.data() + scratch.size()) && before(scratch.data(), values.data() + n))
        return std::unexpected(radix_error::scratch_overlaps);
    if (n < 2)
        return {};

    std::array<std::array<std::uint32_t, 256>, passes> counts{};
    for (std::size_t i = 0; i < n; ++i) {
        const Key k = key_of(values[i]);
        for (unsigned p = 0; p < passes; ++p)
            ++counts[p][static_cast<std::uint8_t>(k >> (8 * p))];
    }
    T *source = values.data();
    T *destination = scratch.data();
    for (unsigned p = 0; p < passes; ++p) {
        std::array<std::uint32_t, 256> &c = counts[p];
        if (c[static_cast<std::uint8_t>(key_of(source[0]) >> (8 * p))] == n)
            continue; // every key has this digit: the pass would copy in order
        std::uint32_t at = 0;
        for (std::uint32_t &bucket : c) {
            const std::uint32_t size = bucket;
            bucket = at;
            at += size;
        }
        for (std::size_t i = 0; i < n; ++i)
            destination[c[static_cast<std::uint8_t>(key_of(source[i]) >> (8 * p))]++] = source[i];
        std::swap(source, destination);
    }
    if (source != values.data())
        std::memcpy(values.data(), source, n * sizeof(T));
    return {};
}
}
