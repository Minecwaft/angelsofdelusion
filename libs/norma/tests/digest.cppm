export module norma_tests.digest;
import std;
import norma;
import madi;
export namespace norma_tests::test_digest {
using namespace norma;
[[=madi::Suite{"digest", "known vectors independent of chunk size"}]] void vectors() {
    std::array<std::byte, 64> b{};
    auto empty = xxh128(source{}, b);
    madi::EXPECT!(empty && hex(*empty)=="99aa06d3014798d86001c324468d497f");
    source abc(as_bytes("abc"));
    for (unsigned n : {1, 2, 3, 64}) {
        auto d = xxh128(abc, buffer(b).first(n));
        madi::EXPECT!(d && hex(*d)=="06b05ab6733a618578af5f94892f3950");
    }
    madi::EXPECT!(!verify_xxh128(abc,digest{},b));
}
[[=madi::Suite{"digest", "streamed stripes and partial final block"}]] void stripes() {
    std::array<std::byte, 4097> data{};
    for (unsigned i = 0; i < data.size(); ++i)
        data[i] = std::byte(i & 255);
    source src{bytes(data)};
    std::array<std::byte, 2048> scratch{};
    madi::EXPECT!(!xxh128(src, {}));
    for (unsigned n : {1, 63, 64, 65, 240, 241, 1024, 2048}) {
        auto value = xxh128(src, buffer(scratch).first(n));
        madi::EXPECT!(value && hex(*value) == "cb53ff7d280ab2cadec49d6c8543d80f");
    }
}
}
