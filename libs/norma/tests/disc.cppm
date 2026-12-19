export module norma_tests.disc;
import std;
import norma;
import madi;
export namespace norma_tests::test_disc {
using namespace norma;
[[=madi::Suite{"disc", "all sector splits and nonzero index"}]] void split() {
    for (auto mode : {layout::mode1, layout::mode2}) {
        std::array<std::byte, 3 * 2352> raw{};
        std::array<std::byte, 4096> ref{}, out{};
        for (unsigned j = 0; j < 2; ++j) {
            auto p = raw.data() + 2352 * (j + 1);
            std::memset(p + 1, 255, 10);
            p[15] = std::byte(mode == layout::mode1 ? 1 : 2);
            for (unsigned i = 0; i < 2048; ++i)
                p[i + (mode == layout::mode1 ? 16 : 24)] = ref[j * 2048 + i] = std::byte(i + j);
        }
        auto d = disc::from(source(raw), mode, 1);
        madi::REQUIRE!(d);
        bool ok = true;
        for (unsigned i = 0; i <= 2048; ++i) {
            ok &= bool(d->read_logical(i, buffer(out).first(2048))) &&
                  !std::memcmp(out.data(), ref.data() + i, 2048);
        }
        madi::EXPECT!(ok && d->read_logical(0,out) && out==ref);
        raw[4704 + 15] = std::byte{};
        auto partial = d->read_logical(2047, buffer(out).first(2));
        madi::EXPECT!(!partial && partial.error().completed==1);
        raw[2352 + 15] = std::byte{};
        madi::EXPECT!(!d->read_logical(0,out));
    }
}
}

export namespace norma_tests::test_disc {
[[=madi::Suite{"disc", "grouped reads validate every raw sector before copying"}]] void grouped() {
    std::array<std::byte, 2352 * 5> b{};
    for (unsigned i = 0; i < 5; ++i) {
        auto p = b.data() + 2352 * i;
        std::memset(p + 1, 255, 10);
        p[15] = std::byte{2};
        std::memset(p + 24, int(i), 2048);
    }
    auto d = disc::from(source(b), layout::mode2, 1);
    std::array<std::byte, 2352 * 4> scratch;
    std::array<std::byte, 4100> expected, actual;
    reader_stats stats;
    madi::REQUIRE!(d && d->read_logical(2047,expected));
    madi::EXPECT!(d->gather(2047,actual,scratch,stats) && actual==expected && stats.read_calls==1);
    actual = {};
    madi::EXPECT!(detail::read_sectors(source(b), d->describe(), 2047, actual, std::span<std::byte>(scratch), nullptr) &&
                  actual == expected);
    b[3 * 2352 + 18] = b[3 * 2352 + 22] = std::byte{32};
    auto bad = d->gather(2047, actual, scratch, stats);
    madi::EXPECT!(!bad && bad.error().at==3*2352+18 && bad.error().completed==2049);
}
}
