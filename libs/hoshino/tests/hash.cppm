export module hoshino_tests.hash;
import std;
import hoshino;
import madi;

namespace hoshino_tests::hash {
inline std::vector<std::byte> pattern(std::size_t n, std::uint32_t seed) {
    std::vector<std::byte> v(n);
    std::uint32_t x = seed * 2654435761u + 7u;
    for (auto &b : v) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        b = static_cast<std::byte>(x);
    }
    return v;
}
inline constexpr std::array<std::size_t, 14> lengths{0,   1,   15,  16,   63,   64,   65,
                                                     127, 128, 129, 1200, 4096, 4099, 65536};
}

export namespace hoshino_tests::hash {
[[=madi::Suite{"hash", "XXH3-128 reference vectors"}]] void vectors() {
    std::array<std::byte, 2048> bytes{};
    std::uint64_t gen = 2654435761u;
    for (auto &v : bytes) {
        v = std::byte(gen >> 56);
        gen *= 11400714785074694797ull;
    }
    struct reference {
        unsigned length;
        std::uint64_t seed;
        hoshino::hash128 digest;
    };
    constexpr std::uint64_t p32 = 2654435761u, p64 = 11400714785074694797ull;
    constexpr reference cases[]{
        {0, 0, {0x6001C324468D497FULL, 0x99AA06D3014798D8ULL}},
        {0, p32, {0x5444F7869C671AB0ULL, 0x92220AE55E14AB50ULL}},
        {1, p32, {0xB53D5557E7F76F8DULL, 0x89B99554BA22467CULL}},
        {6, p32, {0x269D8F70BE98856EULL, 0x5A865B5389ABD2B1ULL}},
        {12, p32, {0x9BE9F9A67F3C7DFBULL, 0xD7E09D518A3405D3ULL}},
        {24, p32, {0xD7304C54EBAD40A9ULL, 0x3162026714A6A243ULL}},
        {48, p32, {0x7BA3C3E453A1934EULL, 0x163ADDE36C072295ULL}},
        {81, p32, {0x703FBB3D7A5F755CULL, 0x2724EC7ADC750FB6ULL}},
        {222, p32, {0xAE995BB8AF917A8DULL, 0x91820016621E97F1ULL}},
        {403, p64, {0x6259F6ECFD6443FDULL, 0xBED311971E0BE8F2ULL}},
        {512, p64, {0x3CE457DE14C27708ULL, 0x925D06B8EC5B8040ULL}},
        {2048, 0, {0xDD59E2C3A5F038E0ULL, 0xF736557FD47073A5ULL}},
        {2048, p32, {0x230D43F30206260BULL, 0x7FB03F7E7186C3EAULL}},
    };
    madi::EXPECT!(hoshino::state_hash128({}) == cases[0].digest);
    for (const auto &[length, seed, digest] : cases) {
        auto data = std::span(bytes).first(length);
        madi::EXPECT!(hoshino::state_hash128(data, seed) == digest);
        bool ok = true;
        for (unsigned split = 0; split <= length; ++split) {
            hoshino::lane_hasher stream(seed, length);
            stream.feed(data.data(), split);
            stream.feed(nullptr, 0);
            stream.feed(data.data() + split, length - split);
            ok &= stream.finish() == digest;
        }
        madi::EXPECT!(ok);
    }
}
[[=madi::Suite{"hash", "unaligned streaming and one-shot agree"}]] void streaming() {
    auto data = pattern(65536 + 64, 123);
    bool ok = true;
    for (auto seed : {0ull, 1ull, 0xdeadbeefcafef00dull})
        for (auto offset : {0u, 1u, 7u, 31u, 63u})
            for (unsigned n : {0,   1,   3,   4,   8,   9,   15,  16,  17,   63,   64,   65,   127,
                               128, 129, 239, 240, 241, 255, 256, 257, 1023, 1024, 1025, 65536}) {
                auto b = std::span(data).subspan(offset, n);
                hoshino::lane_hasher stream(seed, n);
                stream.feed(nullptr, 0);
                for (unsigned i = 0; i < n;) {
                    auto k = std::min(n - i, 1 + (i * 13) % 301);
                    stream.feed(b.data() + i, k);
                    i += k;
                }
                ok &= stream.finish() == hoshino::state_hash128(b, seed);
            }
    madi::EXPECT!(ok);
}
[[=madi::Suite{"hash", "last block paired mutations"}]] void mutations() {
    std::array<std::byte, 256> bytes{};
    for (unsigned n : {64, 128, 256}) {
        auto b = std::span(bytes).first(n);
        auto base = hoshino::state_hash128(b);
        for (unsigned i = n - 64; i < n - 48; ++i) {
            b[i] = std::byte{1};
            madi::EXPECT!(hoshino::state_hash128(b)!=base);
            b[i + 16] = std::byte{1};
            madi::EXPECT!(hoshino::state_hash128(b)!=base);
            madi::EXPECT!(hoshino::lane_hash(b,0)!=base);
            b[i] = b[i + 16] = std::byte{};
        }
    }
}
[[=madi::Suite{"hash", "sensitivity"}]] void sensitivity() {
    auto data = pattern(1200, 9);
    const auto base = hoshino::state_hash128(data);
    madi::EXPECT!(hoshino::state_hash128(data, 1) != base);
    data[600] ^= std::byte{1};
    madi::EXPECT!(hoshino::state_hash128(data) != base);
    std::vector<std::byte> zeros(64), more(65);
    madi::EXPECT!(hoshino::state_hash128(zeros) != hoshino::state_hash128(more));
}
[[=madi::Suite{"hash", "effects"}]] void effects() {
    std::array<std::byte, 64> buf{};
    madi::
        EXPECT_EFFECTS!(hoshino::state_hash128(buf, 0), madi::forbid{madi::allocate, madi::io, madi::blocking, madi::throws});
}
}
