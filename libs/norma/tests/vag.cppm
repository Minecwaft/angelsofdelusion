export module norma_tests.vag;
import std;
import norma;
import madi;
import madi.bench;
import norma_fixtures;
export namespace norma_tests::test_vag {
using namespace norma;
[[=madi::Suite{"vag", "SPU2 ADPCM predictors shift saturation nibble order and allocation audit"}]] void adpcm() {
    std::array<std::byte, 16> b{};
    b[2] = std::byte{0x87};
    spu2::history h{};
    auto f = spu2::decode_frame(b, h);
    madi::REQUIRE!(f);
    madi::EXPECT!(f->pcm[0]==28672&&f->pcm[1]==-32768);
    bool valid = true;
    auto audit = madi::bench::count([&] {
        for (unsigned i = 0; i < 256; ++i) {
            b[0] = std::byte(i);
            spu2::history state{32767, -32768};
            auto a = spu2::decode_frame(b, state);
            valid &= bool(a) == ((i >> 4) < 5 && (i & 15) < 13);
            if (i == 32)
                valid &= a && a->pcm[0] == 32767;
        }
    });
    madi::REQUIRE!(audit&&audit->allocations_tracked);
    madi::EXPECT!(valid&&!audit->allocations);
    b[0] = std::byte{};
    b[1] = std::byte{8};
    madi::EXPECT!(!spu2::decode_frame(b,h));
    for (unsigned n = 0; n < 16; ++n)
        madi::EXPECT!(!spu2::decode_frame(bytes(b).first(n),h));
}
[[=madi::Suite{"vag", "frame flags fixed name and trailing padding"}]] void frames() {
    auto b = fixtures::vag();
    b.resize(96);
    auto a = vag::open(source(b));
    madi::REQUIRE!(a && a->sample_rate()==44100 && a->name().size()==16 && a->padding()==16);
    std::array<std::byte, 19> scratch{};
    auto m = a->markers(scratch);
    madi::EXPECT!(m && *m && (*m)->end==1 && a->sample_capacity()==56 && !a->frame(2));
    b[49] = std::byte{};
    madi::EXPECT!(!a->markers(scratch));
    b[15] = std::byte{31};
    madi::EXPECT!(!vag::open(source(b)));
}
[[=madi::Suite{"vag", "bounded marker reads and termination"}]] void chunks() {
    auto b = fixtures::vag();
    constexpr unsigned n = 1 << 20;
    b.resize(48 + n);
    fixtures::put(b, 12, n, 4, true);
    b[49] = b[65] = std::byte{};
    b[49 + scratch_size - 16] = std::byte{4};
    b[49 + scratch_size] = std::byte{3};
    auto a = vag::open(source(b));
    std::vector<std::byte> scratch(scratch_size);
    madi::REQUIRE!(a && !a->markers(buffer(scratch).first(15)));
    reader_stats stats{};
    auto m = a->markers(scratch, &stats);
    madi::REQUIRE!(m && *m && (*m)->start == scratch_size/16 - 1 && (*m)->end == scratch_size/16);
    madi::EXPECT!(stats.read_calls == 4 && stats.logical_bytes == n && stats.scratch_peak == scratch_size);
    b[49] = std::byte{7};
    stats = {};
    m = a->markers(scratch, &stats);
    madi::EXPECT!(m && !*m && stats.read_calls == 1);
    b[49] = std::byte{4};
    b[65] = std::byte{7};
    madi::EXPECT!(!a->markers(scratch));
}
}
