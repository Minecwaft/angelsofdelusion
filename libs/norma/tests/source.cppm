export module norma_tests.source;
import std;
import norma;
import madi;
export namespace norma_tests::test_source {
using namespace norma;
[[=madi::Suite{"source", "nested ranges and exact ends"}]] void ranges() {
    source s(as_bytes("abcdefgh"));
    auto sub = s.subrange({1, 6});
    madi::REQUIRE!(sub && !sub->subrange({4,3}));
    auto child = sub->subrange({2, 2});
    madi::REQUIRE!(child && child->origin()==3 && child->read_exact(2,{}) && !child->read_exact(3,{}));
    auto b = child->load<2>();
    madi::EXPECT!(b && text_view(*b)=="de" && !child->materialize(1));
}
[[=madi::Suite{"source", "stream progress and budget"}]] void streaming() {
    source s(as_bytes("abcdefg"));
    std::array<std::byte, 3> scratch{};
    reader_stats stats;
    auto ok = s.stream(scratch, [](bytes) -> result<void> { return {}; }, &stats);
    madi::EXPECT!(ok && stats.read_calls==3 && stats.physical_bytes==7);
}
}
