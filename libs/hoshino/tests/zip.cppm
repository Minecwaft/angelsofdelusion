export module hoshino_tests.zip;
import hoshino;
import hoshino.zip;
import std;
import madi;
export namespace hoshino_tests::zip {
[[=madi::Suite{"zip","ZIP CRC32 fold boundaries and unaligned tails"}]] void zip_checksum() {
    madi::EXPECT!(hoshino::zip::crc32({}) == 0);
    madi::EXPECT!(hoshino::zip::crc32(std::as_bytes(std::span("123456789", 9))) == 0xcbf43926u);
    std::array<std::byte, 4128> data{};
    for (unsigned i = 0; i < data.size(); ++i) data[i] = std::byte(i * 71 + i / 13);
    for (unsigned start : {0u, 1u, 7u, 15u, 31u}) {
        unsigned expected = ~0u;
        for (unsigned n = 1; n <= 4096; ++n) {
            expected ^= std::to_integer<unsigned>(data[start + n - 1]);
            for (unsigned bit = 0; bit < 8; ++bit)
                expected = (expected >> 1) ^ ((expected & 1u) ? 0xedb88320u : 0u);
            if (n > 544 && (n & 255u) > 16 && (n & 255u) < 240) continue;
            auto input = std::span<const std::byte>(data).subspan(start, n);
            madi::REQUIRE!(hoshino::zip::crc32(input) == ~expected);
            madi::REQUIRE!(hoshino::crc::words<0xedb88320u>(~0u, input.data(), n) == expected);
        }
    }
}
[[=madi::Suite{"zip","bounded ZIP32 records and checksum"}]] void archive(){
    std::array<std::byte,103> data{};
    auto put=[&](unsigned i,unsigned v){std::memcpy(data.data()+i,&v,4);};
    put(0,0x04034b50);
    put(14,0x352441c2);put(18,3);put(22,3);put(26,1);
    std::memcpy(data.data()+30,"xabc",4);
    put(34,0x02014b50);
    put(50,0x352441c2);put(54,3);put(58,3);put(62,1);
    data[80]=std::byte{'x'};
    put(81,0x06054b50);put(89,0x00010001);put(93,47);put(97,34);
    auto parsed=hoshino::zip::view::parse(data);
    madi::REQUIRE!(parsed);
    auto member=parsed->find("x");
    madi::REQUIRE!(member);
    madi::EXPECT!(member->unpack(3) && !member->unpack(2) && !parsed->find("y"));
    for(unsigned i=0;i<data.size();++i)madi::EXPECT!(!hoshino::zip::view::parse(std::span(data).first(i)));
    // Local and central fields must agree and every variable-length range
    // must stay within its own record area, even for the last member.
    for (auto pos : {0, 6, 8, 14, 18, 22, 26, 28, 30, 34, 42, 44, 50, 54, 58, 62, 64, 66,
                     68, 76, 80, 81, 85, 87, 89, 91, 93, 97, 101}) {
        auto corrupt = data;
        corrupt[pos] ^= std::byte{0xff};
        madi::EXPECT!(!hoshino::zip::view::parse(corrupt));
    }
    data[31]=std::byte{0};
    madi::EXPECT!(!member->unpack(3));
    put(76,34);
    madi::EXPECT!(!hoshino::zip::view::parse(data));
}
}
