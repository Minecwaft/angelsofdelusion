export module norma_tests.archive;
import hoshino;
import std;
import norma;
import madi;
export namespace norma_tests::test_archive {
using namespace norma;
[[=madi::Suite{"archive", "sparse slots and isolated failures"}]] void sparse() {
    auto a = archive::create(source(as_bytes("abc")), 100);
    madi::REQUIRE!(a);
    auto id = a->insert(47, {7, {1, 2}, 4}, "foo");
    auto bad = a->insert(2, {3, {7, 9}, 0});
    madi::REQUIRE!(id && bad && !a->open_stored(*bad) && a->find("foo") && a->find(7));
    auto s = a->open_stored(*id);
    madi::REQUIRE!(s && s->length()==2 && !s->subrange({0,3}));
    auto child = archive::create(*s, 1);
    madi::REQUIRE!(child && !child->open_stored(*id));
    auto empty = child->insert(0, {0, {2, 0}, 0});
    madi::EXPECT!(empty && child->open_stored(*empty));
    std::array<std::byte, 4> b{};
    auto codec = [](const source &src, buffer out) -> result<decoded> {
        auto data = src.load<2>()??;
        out[0] = out[1] = data[0];
        out[2] = out[3] = data[1];
        return decoded{2, 4};
    };
    madi::EXPECT!(decode_into(*s,b,codec,4) && text_view(b)=="bbcc");
    madi::EXPECT!(!decode_into(*s,b,codec,5) && !decode_into(*s,b,codec,4,limits{.expansion=3}));
}
[[=madi::Suite{"archive", "slot budgets and failed insertions"}]] void budgets() {
    limits lim{};
    lim.metadata = unsigned(archive::required_bytes(3)) + 1;
    madi::EXPECT!(!archive::create({}, 4, lim));
    auto empty = archive::create({}, 0, {}, archive_lookup::hashed);
    madi::EXPECT!(empty && !empty->find(0) && !empty->find("x") && !empty->insert(0, {}));
    for (auto policy : {archive_lookup::linear, archive_lookup::hashed}) {
        auto a = archive::create({}, 3, lim, policy);
        madi::REQUIRE!(a);
        auto first = a->insert(2, {17, {}, 0}, "x");
        madi::REQUIRE!(first);
        madi::EXPECT!(!a->describe({1,first->generation}) && !a->describe({3,first->generation}));
        madi::EXPECT!(!a->insert(0, {22, {}, 0}, "y") && !a->find(22));
        madi::EXPECT!(!a->insert(2, {22, {}, 0}) && !a->insert(0, {17, {}, 0}));
        madi::EXPECT!(a->insert(0, {22, {}, 0}) && a->insert(1, {}) && !a->find(""));
        madi::EXPECT!(a->find("x") && a->find(17) && a->describe(*first));
    }
}
[[=madi::Suite{"archive", "dense collision chains and label growth"}]] void indexed() {
    constexpr unsigned count = 20000;
    auto a = archive::create({}, count, {}, archive_lookup::hashed);
    madi::REQUIRE!(a);
    for (unsigned i = 0; i < count; ++i) {
        auto label = std::to_string(i);
        if (i == 1)
            madi::EXPECT!(!a->insert(count-2, {i, {}, 0}, "0"));
        madi::REQUIRE!(a->insert(count-1-i, {i, {}, 0}, label));
    }
    for (unsigned i = 0; i < count; ++i) {
        auto id = a->find(std::to_string(i));
        auto key = a->find(i);
        madi::REQUIRE!(id && key && id->slot == count-1-i && key->slot == id->slot);
        auto entry = a->describe(*id);
        madi::REQUIRE!(entry && entry->key == i);
    }
}
}
