export module norma_tests.binary;
import std;
import hoshino;
import norma;
import madi;
export namespace norma_tests::test_binary {
using namespace norma;
struct pair {
    unsigned char a;
    std::int16_t b;
};
[[=madi::Suite{"binary", "unaligned fields and atomic failures"}]] void read() {
    std::array<unsigned char, 6> a{3, 254, 255, 1, 2, 3};
    cursor c{std::as_bytes(std::span(a))};
    madi::EXPECT!(c.element(2,2) && !c.element(~0ull,2) && !c.element(0,0));
    auto r = c.record<pair>();
    madi::REQUIRE!(r && r->a==3 && r->b==-2);
    madi::EXPECT!(!c.dual<std::uint16_t>() && !c.terminated(3) && !c.advance(-4) && c.position()==3);
    madi::EXPECT!(c.read_be<std::uint16_t>()==258);
}
[[=madi::Suite{"binary", "checked ranges and arithmetic"}]] void bounds() {
    byte_range a{8, 2};
    madi::EXPECT!(a.contains({10,0}) && !a.intersects({10,1}) && a.intersects({9,3}));
    madi::EXPECT!(bits(15,2,2)==3 && !bits(1,63,2));
}
}

export namespace norma_tests::test_binary {
struct [[=on_disc{9}]] mixed {
    unsigned char id;
    [[=dual_endian{}]] std::uint16_t length;
    [[=big_endian{}]] std::uint16_t values[2];
};
constexpr bool golden() {
    std::array<std::byte, 9> b{std::byte{1}, std::byte{3}, std::byte{},  std::byte{}, std::byte{3},
                               std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
    auto fields = bytes(b).subspan(1, 4);
    if (!mirrors<std::uint16_t>(fields) || hoshino::load_be<std::uint16_t>(b, 5) != 258 ||
        hoshino::load_le<std::uint16_t>(b, 5) != 513)
        return false;
    b[4] = std::byte{};
    picture_info p{};
    p.encoding = 3;
    p.width = 2;
    p.height = 2;
    p.total = 64;
    p.header = 48;
    p.image_bytes = 16;
    elf32::header h{};
    h.machine = 8;
    h.version = 1;
    return !mirrors<std::uint16_t>(fields) && sum_fits(0, ~0ull) && !sum_fits(1, ~0ull) &&
           vag::valid_frames({32, 0, 16, 44100}, 64) && !vag::valid_frames({32, 0, 15, 44100}, 64) &&
           tim2::valid_storage(p, 64) && !tim2::valid_storage(p, 63) && elf32::supported(h) &&
           !elf32::supported({}) && detail::path_key("A.;1") == detail::path_key("a") &&
           lba_range{2, 3, 1}.logical().begin == 4099;
}
static_assert(golden());
[[=madi::Suite{"binary", "runtime and constexpr golden contracts agree"}]] void encoded() {
    madi::EXPECT!(golden());
    std::array<unsigned char, 9> b{1, 3, 0, 0, 3, 1, 2, 3, 4};
    cursor c(std::as_bytes(std::span{b}));
    auto m = c.record<mixed>();
    madi::EXPECT!(m && m->length==3 && m->values[0]==258 && m->values[1]==772 && c.position()==9);
    b[4] = 4;
    cursor broken(std::as_bytes(std::span{b}));
    madi::EXPECT!(!broken.record<mixed>() && broken.position()==0);
}
}
