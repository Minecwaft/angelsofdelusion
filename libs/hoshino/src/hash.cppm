module;
#define XXH_STATIC_LINKING_ONLY
#include <xxhash.h>
export module hoshino:hash;
import std;

// The external routines read the input span and touch only the caller-owned state. With a
// non-null state and no external secret, reset and update cannot fail.
consteval {
    namespace fx = std::meta::effects;
    fx::model_from_signature(^^XXH3_128bits_withSeed);
    fx::model_from_signature(^^XXH3_128bits_reset_withSeed);
    fx::model_from_signature(^^XXH3_128bits_update);
    fx::model_from_signature(^^XXH3_128bits_digest);
    fx::model_from_signature(^^XXH32);
    fx::model_from_signature(^^XXH3_64bits);
}

export namespace hoshino {
// Stable field IDs and schema fingerprints.
constexpr std::uint32_t fnv1a_32(std::string_view name) noexcept {
    std::uint32_t h = 2166136261u;
    for (unsigned char c : name) h = (h ^ c) * 16777619u;
    return h;
}
struct fnv64 {
    std::uint64_t h = 14695981039346656037ull;
    constexpr void mix(std::uint64_t x) noexcept { h = (h ^ x) * 1099511628211ull; }
    constexpr void append(std::string_view s) noexcept {
        for (unsigned char c : s) mix(c);
    }
    constexpr void add(std::uint64_t x) noexcept {
        for (unsigned i = 0; i < 64; i += 8) mix((x >> i) & 255u);
    }
    constexpr void add(std::string_view s) noexcept { add(s.size()); append(s); }
};
constexpr std::uint64_t fnv1a_64(std::string_view s) noexcept {
    fnv64 f;
    f.append(s);
    return f.h;
}

struct hash128 {
    std::uint64_t lo{}, hi{};
    constexpr bool operator==(const hash128 &) const noexcept = default;
};
static_assert(sizeof(hash128) == 16);
inline constexpr std::string_view state_digest_id = "XXH3-128/v1";

[[=std::meta::effects::performs{std::meta::effect_class::none}]] inline hash128
    state_hash128([[=std::meta::effects::reads]] std::span<const std::byte> data, std::uint64_t seed = 0) noexcept {
    const auto digest = XXH3_128bits_withSeed(data.data(), data.size(), seed);
    return {digest.low64, digest.high64};
}

class lane_hasher {
    XXH3_state_t state_{};
    std::uint64_t remaining_;

  public:
    [[=std::meta::effects::modifies_object]]
    lane_hasher(std::uint64_t seed, std::uint64_t total) noexcept
        : remaining_(total) {
        (void)XXH3_128bits_reset_withSeed(&state_, seed);
    }
    [[=std::meta::effects::modifies_object]]
    void feed([[=std::meta::effects::reads]] const void *data, std::size_t n) noexcept pre(n <= remaining_) {
        if (n)
            (void)XXH3_128bits_update(&state_, data, n);
        remaining_ -= n;
    }
    [[=std::meta::effects::reads_object]]
    hash128 finish() const noexcept pre(remaining_ == 0) {
        auto digest = XXH3_128bits_digest(&state_);
        return {digest.low64, digest.high64};
    }
};
inline hash128 lane_hash(std::span<const std::byte> data, std::uint64_t seed) noexcept {
    lane_hasher stream(seed, data.size());
    stream.feed(data.data(), data.size());
    return stream.finish();
}
namespace kernels {
inline auto xx32(const void *data, std::size_t n) noexcept { return XXH32(data, n, 0); }
inline auto xx64(const void *data, std::size_t n) noexcept { return XXH3_64bits(data, n); }
}
}
