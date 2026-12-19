module;
#include <immintrin.h>
export module hoshino:delta;
import std;
import :result;
import :effects;

export namespace hoshino {
[[gnu::always_inline]] inline std::uint64_t tail_mask(std::size_t n) noexcept {
    // bzhi keeps every bit for an index of 64; min() keeps the index in range without a branch.
    return _bzhi_u64(~0ull, static_cast<unsigned>(std::min<std::size_t>(n, 64)));
}
}

export namespace hoshino::delta {
enum class failure : std::uint8_t {
    no_room,   // the output is shorter than the encoding (the bound always suffices)
    malformed, // truncated, out of range, or bytes left over
    too_large, // a block-codec image above 4 GiB
};

constexpr std::size_t sparse_bound(std::size_t bytes) noexcept {
    const std::size_t blocks = (bytes + 63) / 64;
    return (blocks + 63) / 64 * 8 + blocks * 8 + bytes;
}

[[=hoshino::pure]] [[gnu::always_inline]] inline result<std::size_t, failure>
sparse_encode(std::span<const std::byte> baseline, std::span<const std::byte> current, std::span<std::byte> out) noexcept
    pre(baseline.size() == current.size()) {
    const std::size_t n = current.size();
    const std::byte *base = baseline.data(), *cur = current.data();
    std::byte *dst = out.data();
    const std::size_t room = out.size();
    std::size_t pos = 0;
    for (std::size_t group = 0; group < n; group += 4096) {
        if (room - pos < 8)
            return std::unexpected(failure::no_room);
        const std::size_t bitmap_at = pos;
        pos += 8;
        std::uint64_t bitmap = 0;
        const std::size_t group_end = std::min(n, group + 4096);
        for (std::size_t at = group; at < group_end; at += 64) {
            const __mmask64 lanes = tail_mask(n - at);
            const __m512i x = _mm512_xor_si512(_mm512_maskz_loadu_epi8(lanes, cur + at),
                                               _mm512_maskz_loadu_epi8(lanes, base + at));
            const __mmask64 changed = _mm512_test_epi8_mask(x, x);
            if (changed == 0)
                continue;
            const auto count = static_cast<std::size_t>(_mm_popcnt_u64(changed));
            if (room - pos < 8 + count)
                return std::unexpected(failure::no_room);
            bitmap |= 1ull << ((at - group) / 64);
            const std::uint64_t mask = changed;
            std::memcpy(dst + pos, &mask, 8);
            pos += 8;
            _mm512_mask_storeu_epi8(dst + pos, tail_mask(count), _mm512_maskz_compress_epi8(changed, x));
            pos += count;
        }
        std::memcpy(dst + bitmap_at, &bitmap, 8);
    }
    return pos;
}

// Rebuilds `out` from `baseline` and a sparse_encode output. `out` may be `baseline` itself (the
// same bytes, updated in place) but must not otherwise overlap it.
[[=hoshino::pure]] [[gnu::always_inline]] inline result<void, failure>
sparse_decode(std::span<const std::byte> baseline, std::span<const std::byte> delta, std::span<std::byte> out) noexcept
    pre(baseline.size() == out.size()) {
    const std::size_t n = out.size();
    const std::byte *base = baseline.data(), *src = delta.data();
    std::byte *dst = out.data();
    const std::size_t size = delta.size();
    std::size_t pos = 0;
    for (std::size_t group = 0; group < n; group += 4096) {
        if (size - pos < 8)
            return std::unexpected(failure::malformed);
        std::uint64_t bitmap;
        std::memcpy(&bitmap, src + pos, 8);
        pos += 8;
        const std::size_t group_end = std::min(n, group + 4096);
        const std::size_t blocks = (group_end - group + 63) / 64;
        if (blocks < 64 && (bitmap >> blocks) != 0)
            return std::unexpected(failure::malformed);
        for (std::size_t at = group; at < group_end; at += 64) {
            const __mmask64 lanes = tail_mask(n - at);
            const __m512i b = _mm512_maskz_loadu_epi8(lanes, base + at);
            if ((bitmap >> ((at - group) / 64) & 1) == 0) {
                if (dst != base)
                    _mm512_mask_storeu_epi8(dst + at, lanes, b);
                continue;
            }
            if (size - pos < 8)
                return std::unexpected(failure::malformed);
            std::uint64_t mask;
            std::memcpy(&mask, src + pos, 8);
            pos += 8;
            const auto count = static_cast<std::size_t>(_mm_popcnt_u64(mask));
            if (mask == 0 || (mask & ~lanes) != 0 || size - pos < count)
                return std::unexpected(failure::malformed);
            const __m512i packed = _mm512_maskz_loadu_epi8(tail_mask(count), src + pos);
            pos += count;
            _mm512_mask_storeu_epi8(dst + at, lanes, _mm512_xor_si512(b, _mm512_maskz_expand_epi8(mask, packed)));
        }
    }
    if (pos != size)
        return std::unexpected(failure::malformed);
    return {};
}

struct block_header {
    std::uint32_t magic, base_size, target_size, blocks;
};
static_assert(sizeof(block_header) == 16);
inline constexpr std::uint32_t block_magic = 0x544C4452u; // "RDLT"
inline constexpr std::size_t block_entry = 8 + 64;        // u32 block index, u32 zero, 64 bytes of XOR

// Largest block delta for these sizes.
constexpr std::size_t block_bound(std::size_t, std::size_t target_size) noexcept {
    return sizeof(block_header) + (target_size + 63) / 64 * block_entry;
}

namespace detail {
// The 64 bytes of `bytes` at block b, zero beyond `size`.
inline __m512i load_block(const std::byte *bytes, std::size_t size, std::size_t b) noexcept {
    const std::size_t at = b * 64;
    if (at >= size)
        return _mm512_setzero_si512();
    return _mm512_maskz_loadu_epi8(tail_mask(size - at), bytes + at);
}
inline void put_block(std::byte *out, std::size_t b, __m512i x) noexcept {
    const std::uint32_t index[2]{static_cast<std::uint32_t>(b), 0};
    std::memcpy(out, index, 8);
    _mm512_storeu_si512(out + 8, x);
}
}

// XOR delta from `base` to `target`: the 64-byte blocks that differ. Returns the delta's size.
inline result<std::size_t, failure> block_encode(std::span<const std::byte> base, std::span<const std::byte> target,
                                                 std::span<std::byte> out) noexcept {
    if (base.size() > ~0u || target.size() > ~0u)
        return std::unexpected(failure::too_large);
    if (out.size() < sizeof(block_header))
        return std::unexpected(failure::no_room);
    // Blocks past the target's end are dropped by apply (the image is truncated), so only the
    // target's blocks are compared.
    const std::size_t blocks = (target.size() + 63) / 64;
    std::size_t at = sizeof(block_header);
    std::uint32_t written = 0;
    const std::size_t whole = std::min(base.size(), target.size()) / 64;
    std::size_t b = 0;
    for (; b + 4 <= whole; b += 4) {
        const std::byte *pb = base.data() + b * 64, *pt = target.data() + b * 64;
        const __m512i x0 = _mm512_xor_si512(_mm512_loadu_si512(pb), _mm512_loadu_si512(pt));
        const __m512i x1 = _mm512_xor_si512(_mm512_loadu_si512(pb + 64), _mm512_loadu_si512(pt + 64));
        const __m512i x2 = _mm512_xor_si512(_mm512_loadu_si512(pb + 128), _mm512_loadu_si512(pt + 128));
        const __m512i x3 = _mm512_xor_si512(_mm512_loadu_si512(pb + 192), _mm512_loadu_si512(pt + 192));
        const __m512i any = _mm512_or_si512(_mm512_or_si512(x0, x1), _mm512_or_si512(x2, x3));
        if (_mm512_test_epi64_mask(any, any) == 0) [[likely]]
            continue;
        const __m512i xs[4]{x0, x1, x2, x3};
        for (std::size_t k = 0; k < 4; ++k) {
            if (_mm512_test_epi64_mask(xs[k], xs[k]) == 0)
                continue;
            if (at + block_entry > out.size())
                return std::unexpected(failure::no_room);
            detail::put_block(out.data() + at, b + k, xs[k]);
            at += block_entry;
            ++written;
        }
    }
    for (; b < blocks; ++b) {
        const __m512i x = _mm512_xor_si512(detail::load_block(base.data(), base.size(), b),
                                           detail::load_block(target.data(), target.size(), b));
        if (_mm512_test_epi64_mask(x, x) == 0)
            continue;
        if (at + block_entry > out.size())
            return std::unexpected(failure::no_room);
        detail::put_block(out.data() + at, b, x);
        at += block_entry;
        ++written;
    }
    const block_header h{block_magic, static_cast<std::uint32_t>(base.size()), static_cast<std::uint32_t>(target.size()),
                         written};
    std::memcpy(out.data(), &h, sizeof h);
    return at;
}

// Turns `image` (its first base_size bytes) into the delta's target in place; returns the target
// size. Every block index is checked against the target size and image.size() before any write.
inline result<std::size_t, failure> block_apply(std::span<std::byte> image, std::size_t base_size,
                                                std::span<const std::byte> delta) noexcept {
    block_header h;
    if (delta.size() < sizeof h)
        return std::unexpected(failure::malformed);
    std::memcpy(&h, delta.data(), sizeof h);
    if (h.magic != block_magic || h.base_size != base_size || h.target_size > image.size() ||
        delta.size() != sizeof h + std::size_t{h.blocks} * block_entry)
        return std::unexpected(failure::malformed);
    const std::size_t limit = (std::size_t{h.target_size} + 63) / 64;
    for (std::uint32_t k = 0; k < h.blocks; ++k) {
        std::uint32_t index;
        std::memcpy(&index, delta.data() + sizeof h + std::size_t{k} * block_entry, 4);
        if (index >= limit)
            return std::unexpected(failure::malformed);
    }
    if (h.target_size > base_size)
        std::memset(image.data() + base_size, 0, h.target_size - base_size);
    for (std::uint32_t k = 0; k < h.blocks; ++k) {
        const std::byte *entry = delta.data() + sizeof h + std::size_t{k} * block_entry;
        std::uint32_t index;
        std::memcpy(&index, entry, 4);
        const std::size_t at = std::size_t{index} * 64;
        const __mmask64 m = tail_mask(h.target_size - at);
        const __m512i cur = _mm512_maskz_loadu_epi8(m, image.data() + at);
        _mm512_mask_storeu_epi8(image.data() + at, m, _mm512_xor_si512(cur, _mm512_loadu_si512(entry + 8)));
    }
    return std::size_t{h.target_size};
}
}

export namespace hoshino::delta::reference {
// Scalar twin of sparse_encode, byte for byte the same format; tests compare against it.
inline std::size_t sparse_encode(std::span<const std::byte> baseline, std::span<const std::byte> current,
                                 std::span<std::byte> out) noexcept {
    std::size_t pos = 0;
    for (std::size_t group = 0; group < current.size(); group += 4096) {
        const std::size_t bitmap_at = pos;
        pos += 8;
        std::uint64_t bitmap = 0;
        for (std::size_t at = group; at < std::min(current.size(), group + 4096); at += 64) {
            std::uint64_t mask = 0;
            for (std::size_t j = 0; j < 64 && at + j < current.size(); ++j)
                mask |= std::uint64_t{current[at + j] != baseline[at + j]} << j;
            if (mask == 0)
                continue;
            bitmap |= 1ull << ((at - group) / 64);
            std::memcpy(out.data() + pos, &mask, 8);
            pos += 8;
            for (std::size_t j = 0; j < 64; ++j)
                if (mask >> j & 1)
                    out[pos++] = current[at + j] ^ baseline[at + j];
        }
        std::memcpy(out.data() + bitmap_at, &bitmap, 8);
    }
    return pos;
}
}
