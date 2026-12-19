export module norma_tests.system_cnf;
import std;
import norma;
import madi;
export namespace norma_tests::test_system_cnf {
using namespace norma;
[[=madi::Suite{"config", "boot paths stay virtual"}]] void parse() {
    auto c = system_cnf::parse(source(as_bytes("BOOT2 = \"cdrom0:\\TEST;1\"\r\nver=1\nOTHER=abc")));
    madi::EXPECT!(c && c->boot_path()=="TEST;1" && c->version()=="1" && c->unknown().size()==1);
    madi::EXPECT!(!system_cnf::parse(source(as_bytes("VER=1\nver=2"))));
    for (auto v : {"BOOT2=host0:a", "BOOT2=cdrom0:/../x", "BOOT=a"}) {
        auto bad = system_cnf::parse(source(as_bytes(v)));
        madi::EXPECT!(bad && !bad->boot_path());
    }
}
}
