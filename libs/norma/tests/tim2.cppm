export module norma_tests.tim2;
import std;
import norma;
import madi;
import norma_fixtures;
export namespace norma_tests::test_tim2 {
using namespace norma;
[[=madi::Suite{"tim2", "direct indexed and padded picture alignment"}]] void pictures() {
    for (unsigned align : {16, 128}) {
        auto b = fixtures::tim2(align);
        auto t = tim2::open(source(b));
        madi::REQUIRE!(t && t->count()==2 && !t->picture(2));
        auto p = t->picture(1);
        madi::REQUIRE!(p && p->info().colors==16);
        auto pal = p->palette_payload();
        madi::EXPECT!(pal && pal->length()==64 && p->level(0) && !p->level(1));
        b.pop_back();
        madi::EXPECT!(!tim2::open(source(b)));
    }
}
[[=madi::Suite{"tim2", "mipmap bounds"}]] void mip() {
    auto b = fixtures::tim2(16);
    b.resize(116);
    fixtures::put(b, 6, 1, 2);
    fixtures::put(b, 16, 100);
    fixtures::put(b, 24, 20);
    fixtures::put(b, 28, 80, 2);
    b[33] = std::byte{2};
    fixtures::put(b, 80, 16);
    fixtures::put(b, 84, 4);
    auto t = tim2::open(source(b));
    madi::REQUIRE!(t);
    auto p = t->picture(0);
    madi::EXPECT!(p && p->level(1));
    b[84] = std::byte{5};
    madi::EXPECT!(!tim2::open(source(b)));
}
}

export namespace norma_tests::test_tim2 {
[[=madi::Suite{"tim2", "all five encodings and unknown mip layouts"}]] void encodings() {
    for (unsigned i = 1; i <= 5; ++i) {
        auto b = fixtures::tim2(16);
        fixtures::put(b, 6, 1, 2);
        b[35] = std::byte(i);
        if (i >= 4) {
            unsigned n = i == 4 ? 16 : 256;
            fixtures::put(b, 16, 64 + n * 4);
            fixtures::put(b, 20, n * 4);
            fixtures::put(b, 30, n, 2);
            b[34] = std::byte{3};
            b.resize(80 + n * 4);
        }
        madi::EXPECT!(tim2::open(source(b)));
        b[36] = std::byte{};
        madi::EXPECT!(!tim2::open(source(b)));
    }
    auto b = fixtures::tim2(16);
    fixtures::put(b, 6, 1, 2);
    fixtures::put(b, 16, 96);
    fixtures::put(b, 24, 32);
    fixtures::put(b, 28, 64, 2);
    b[33] = std::byte{2};
    auto t = tim2::open(source(b));
    madi::REQUIRE!(t);
    auto p = t->picture(0);
    madi::EXPECT!(p && p->image_payload() && !p->level(0));
}
[[=madi::Suite{"tim2", "GS PSMT8 swizzle, CSM1 CLUT order and PSMCT16 expansion"}]] void gs_storage() {
    for (std::size_t pitch : {16u, 32u, 64u}) {
        std::vector<bool> seen(pitch * 16);
        bool unique = true;
        for (std::size_t y = 0; y < 16; ++y)
            for (std::size_t x = 0; x < pitch; ++x) {
                auto at = gs::psmt8_swizzled(x, y, pitch);
                unique &= at < seen.size() && !seen[at];
                if (at < seen.size()) seen[at] = true;
            }
        madi::EXPECT!(unique);
    }
    std::array<bool, 256> clut{};
    bool involution = true;
    for (unsigned k = 0; k < 256; ++k) {
        clut[gs::csm1_index(k)] = true;
        involution &= gs::csm1_index(gs::csm1_index(k)) == k;
    }
    madi::EXPECT!(involution && std::ranges::all_of(clut, std::identity{}) && gs::csm1_index(8) == 16);
    constexpr auto white = gs::rgba8_from_psmct16(0xFFFF), red = gs::rgba8_from_psmct16(0x001F);
    static_assert(white == std::array{std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255}});
    madi::EXPECT!(red[0] == std::byte{255} && red[1] == std::byte{} && red[3] == std::byte{});
    std::array<std::byte, 16 * 8> pixels{};
    std::array<std::byte, 1024> palette{};
    std::array<std::byte, 16 * 8 * 4> rgba{};
    pixels[gs::psmt8_swizzled(3, 2, 16)] = std::byte{8};
    palette[4 * 16] = std::byte{0x5A};
    gs::expand_psmt8(pixels, 16, 16, 8, palette, rgba, true);
    madi::EXPECT!(rgba[4 * (2 * 16 + 3)] == std::byte{0x5A});
}
}
