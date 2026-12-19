export module sunna_tests.delta;
import std;
import hoshino;
import madi;
import sunna;

namespace sunna_tests::delta {
std::vector<std::byte> make(std::size_t n, std::uint64_t seed) {
    std::vector<std::byte> v(n);
    for (std::size_t i = 0; i < n; ++i) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        v[i] = static_cast<std::byte>(seed >> 56);
    }
    return v;
}
std::vector<std::byte> mutate(std::vector<std::byte> v, std::size_t changes, std::uint64_t seed) {
    for (std::size_t k = 0; k < changes && !v.empty(); ++k) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        v[(seed >> 33) % v.size()] ^= std::byte{static_cast<unsigned char>(1 + (seed >> 20) % 255)};
    }
    return v;
}
}

export namespace sunna_tests::delta {
[[=madi::Suite{"delta", "kernels match the scalar twin and round-trip"}]] void twin() {
    for (const std::size_t n : {0uz, 1uz, 63uz, 64uz, 65uz, 4095uz, 4096uz, 4097uz, 20'000uz}) {
        for (const std::size_t changes : {0uz, 1uz, 7uz, 300uz, 50'000uz}) {
            const auto base = make(n, n + 1);
            const auto cur = mutate(base, changes, changes * 31 + n);
            std::vector<std::byte> fast(hoshino::delta::sparse_bound(n)), slow(hoshino::delta::sparse_bound(n));
            const auto len = hoshino::delta::sparse_encode(base, cur, fast);
            madi::REQUIRE!(len.has_value());
            const std::size_t m = hoshino::delta::reference::sparse_encode(base, cur, slow);
            madi::EXPECT!(*len == m);
            madi::EXPECT!(std::equal(fast.begin(), fast.begin() + m, slow.begin()));
            std::vector<std::byte> out(n);
            madi::EXPECT_MATCH!(hoshino::delta::sparse_decode(base, std::span(fast).first(*len), out), {.value});
            madi::EXPECT!(out == cur);
            auto inplace = base;
            madi::EXPECT_MATCH!(hoshino::delta::sparse_decode(inplace, std::span(fast).first(*len), inplace), {.value});
            madi::EXPECT!(inplace == cur);
        }
    }
}

[[=madi::Suite{"delta", "sizes"}]] void sizes() {
    const auto base = make(10'000, 7);
    std::vector<std::byte> out(hoshino::delta::sparse_bound(base.size()));
    madi::EXPECT_MATCH!(hoshino::delta::sparse_encode(base, base, out), {.value: 24});
    madi::EXPECT_MATCH!(hoshino::delta::sparse_encode(base, mutate(base, 1, 3), out), {.value: 24 + 8 + 1});
    std::vector<std::byte> small(20);
    madi::EXPECT_MATCH!(hoshino::delta::sparse_encode(base, base, small), {.error: hoshino::delta::failure::no_room});
    static_assert(hoshino::delta::sparse_bound(64) == 8 + 8 + 64 && hoshino::delta::sparse_bound(0) == 0);
}

[[=madi::Suite{"delta", "malformed input is rejected"}]] void malformed() {
    const auto base = make(100, 9);
    const auto cur = mutate(base, 5, 1);
    std::vector<std::byte> d(hoshino::delta::sparse_bound(100));
    const std::size_t n = hoshino::delta::sparse_encode(base, cur, d).value_or(0);
    std::vector<std::byte> out(100);
    using error = hoshino::delta::failure;
    madi::EXPECT_MATCH!(hoshino::delta::sparse_decode(base, std::span(d).first(n - 1), out), {.error: error::malformed});
    madi::EXPECT_MATCH!(hoshino::delta::sparse_decode(base, std::span(d).first(n + 1), out), {.error: error::malformed});
    madi::EXPECT_MATCH!(hoshino::delta::sparse_decode(base, std::span(d).first(4), out), {.error: error::malformed});
    auto bad = d;
    bad[0] |= std::byte{0x04};
    madi::EXPECT_MATCH!(hoshino::delta::sparse_decode(base, std::span(bad).first(n), out), {.error: error::malformed});
    std::vector<std::byte> tail(hoshino::delta::sparse_bound(100));
    auto last = base;
    last[99] ^= std::byte{1};
    const std::size_t t = hoshino::delta::sparse_encode(base, last, tail).value_or(0);
    tail[8 + 7] |= std::byte{0x80}; // mask bit 63 of the second block
    madi::EXPECT_MATCH!(hoshino::delta::sparse_decode(base, std::span(tail).first(t), out), {.error: error::malformed});
}

[[=madi::Suite{"delta", "effects"}]] void effects() {
    std::array<std::byte, 256> a{}, b{}, o{};
    std::array<std::byte, hoshino::delta::sparse_bound(256)> d{};
    const std::span<const std::byte> ca(a), cb(b), cd(d);
    const std::span<std::byte> so(o), sd(d);
    constexpr auto forbid = madi::forbid{madi::allocate, madi::deallocate, madi::io, madi::blocking, madi::throws, madi::unknown};
    madi::EXPECT_EFFECTS!(hoshino::delta::sparse_encode(ca, cb, sd), forbid);
    madi::EXPECT_EFFECTS!(hoshino::delta::sparse_decode(ca, cd, so), forbid);
}
}
