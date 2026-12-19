export module norma_tests.elf;
import std;
import norma;
import madi;
import norma_fixtures;
export namespace norma_tests::test_elf {
using namespace norma;
[[=madi::Suite{"elf", "stripped image and zero fill"}]] void load() {
    auto b = fixtures::elf();
    auto e = elf32::open(source(b));
    madi::REQUIRE!(e);
    madi::EXPECT!(e->file_offset(4097)==85 && e->virtual_address(85)==4097 && !e->file_offset(4098));
    b.pop_back();
    madi::EXPECT!(!elf32::open(source(b)));
}
[[=madi::Suite{"elf", "bounded symbol names"}]] void symbols() {
    auto b = fixtures::elf();
    b.resize(256);
    using fixtures::put;
    put(b, 32, 88);
    put(b, 46, 40, 2);
    put(b, 48, 3, 2);
    put(b, 50, 1, 2);
    put(b, 132, 3);
    put(b, 144, 224);
    put(b, 148, 8);
    put(b, 168, 1);
    put(b, 172, 2);
    put(b, 184, 208);
    put(b, 188, 16);
    put(b, 192, 1);
    put(b, 204, 16);
    put(b, 208, 5);
    fixtures::text(b, 225, "sym");
    fixtures::text(b, 229, "ok");
    auto e = elf32::open(source(b));
    madi::REQUIRE!(e);
    madi::EXPECT!(e->find_section("sym")==2 && e->symbol_name(2,0)=="ok");
}
}
