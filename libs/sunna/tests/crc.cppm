export module sunna_tests.crc;
import std;
import hoshino;
import madi;
import sunna;

namespace sunna_tests::crc {
constexpr std::array<std::byte, 9> check_input() {
    std::array<std::byte, 9> out{};
    for (std::size_t i = 0; i < 9; ++i)
        out[i] = static_cast<std::byte>('1' + i);
    return out;
}
inline std::vector<std::byte> pattern(std::size_t n, std::uint32_t seed) {
    std::vector<std::byte> v(n);
    std::uint32_t x = seed * 2654435761u + 1u;
    for (auto &b : v) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        b = static_cast<std::byte>(x);
    }
    return v;
}
inline constexpr std::array<std::size_t, 22> lengths{0,   1,   7,   8,   15,  16,  63,   64,   65,   127,  128,
                                                     129, 255, 256, 257, 511, 512, 1023, 1176, 1200, 1299, 4099};
}

export namespace sunna_tests::crc {
[[=madi::Suite{"crc", "check value"}, =madi::constant]] constexpr void check_value() {
    madi::EXPECT!(hoshino::crc::crc32c(check_input()) == 0xE3069283u);
    madi::EXPECT!(hoshino::crc::crc32c(std::span<const std::byte>{}) == 0u);
}

[[=madi::Suite{"crc", "chaining"}, =madi::constant]] constexpr void chaining() {
    const auto all = check_input();
    const std::span<const std::byte> s{all};
    madi::EXPECT!(hoshino::crc::crc32c(s.subspan(4), hoshino::crc::crc32c(s.first(4))) == hoshino::crc::crc32c(s));
}

[[=madi::Suite{"crc", "kernels agree"}]] void kernels_agree() {
    for (auto n : lengths) {
        const auto data = pattern(n, static_cast<std::uint32_t>(n));
        const auto soft = hoshino::crc::kernels::crc32c_soft(data, 0x1234u);
        madi::EXPECT!(hoshino::crc::kernels::crc32c_sse42(data, 0x1234u) == soft);
        madi::EXPECT!(hoshino::crc::kernels::crc32c_vpclmul(data, 0x1234u) == soft);
        madi::EXPECT!(hoshino::crc::crc32c(data, 0x1234u) == soft);
    }
}

[[=madi::Suite{"crc", "runtime check value"}]] void runtime_check_value() {
    madi::EXPECT!(hoshino::crc::crc32c(check_input()) == 0xE3069283u);
}
}

export namespace sunna_tests::crc {
[[=madi::Suite{"crc", "effects"}]] void effects() {
    std::array<std::byte, 64> buf{};
    madi::EXPECT_EFFECTS!(hoshino::crc::crc32c(buf, 0), madi::forbid{madi::allocate, madi::io, madi::blocking, madi::throws});
}
}
