export module hoshino:rng;
import std;

export namespace hoshino {
constexpr std::uint64_t splitmix64_mix(std::uint64_t z) noexcept {
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
struct rng {
    std::uint64_t state{};

    constexpr std::uint64_t next() noexcept {
        return splitmix64_mix(state += 0x9E3779B97F4A7C15ull);
    }
    constexpr std::uint32_t next_u32() noexcept { return static_cast<std::uint32_t>(next() >> 32); }
    // Uniform in [0, n) by multiply-shift (Lemire), without a division; 0 when n is 0.
    constexpr std::uint64_t below(std::uint64_t n) noexcept {
        return static_cast<std::uint64_t>((static_cast<unsigned __int128>(next()) * n) >> 64);
    }
    // Uniform in [0, 1) with a 24-bit mantissa.
    constexpr float unit_f32() noexcept { return static_cast<float>(next_u32() >> 8) * (1.0f / 16777216.0f); }
};
static_assert(sizeof(rng) == 8 && std::is_trivially_copyable_v<rng>);
}
