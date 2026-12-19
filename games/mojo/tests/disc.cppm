export module mojo_tests.disc;
import std;
import norma.report;
import mojo.rez;
import mojo.catalog;
import madi;
export namespace mojo_tests::disc {
using namespace norma;
std::vector<std::byte> fixture() {
    std::vector<std::byte> data(8192);
    auto put = [&](unsigned at, unsigned v) { std::memcpy(data.data() + at, &v, 4); };
    put(6148, 52);
    put(6152, 2);
    put(4100, 4096);
    put(4108, 19 | (2048u << 16));
    put(2048, 2);
    put(2068, 2048);
    put(2076, 42);
    return data;
}
[[=madi::Suite{"disc", "sparse archive tables trailers and truncation"}]] void archive() {
    auto b = fixture();
    auto dir = mojo::rez::directory::open(source(b));
    madi::REQUIRE!(dir && dir->first==52 && dir->table==4096 && dir->slots[1].zero());
    auto group = dir->slots.front();
    auto children = dir->children(group, 2);
    madi::REQUIRE!(children && children->size()==2 && children->front().type==42 && children->back().zero());
    madi::EXPECT!(!dir->children(group,1));
    group.flags = 15;
    madi::EXPECT!(!dir->children(group,2));
    b[2048] = std::byte{255};
    madi::EXPECT!(!dir->children(dir->slots[0],300));
    madi::EXPECT!(!mojo::rez::directory::open(source(bytes(b).first(2047))));
    b[6155] = std::byte{255};
    madi::EXPECT!(!mojo::rez::directory::open(source(b)));
}
[[=madi::Suite{"disc", "overlapping copies and decode failures"}]] void codec() {
    std::array<std::byte, 10> packed{};
    packed[0] = std::byte{6};
    packed[4] = std::byte{0x81};
    packed[5] = std::byte{'A'};
    packed[6] = std::byte{5};
    packed[7] = std::byte{1};
    std::array<std::byte, 6> out{};
    auto count = mojo::rez::expand(packed, out, 6);
    madi::REQUIRE!(count && count->consumed==9 && text_view(out)=="AAAAAA");
    for (unsigned n = 0; n < 9; ++n)
        madi::EXPECT!(!mojo::rez::expand(bytes(packed).first(n),out,6));
    madi::EXPECT!(!mojo::rez::expand(packed,out,5) && !mojo::rez::expand(packed,out,6,limits{.expansion=5}));
    for (unsigned n : {0, 2}) {
        packed[7] = std::byte(n);
        madi::EXPECT!(!mojo::rez::expand(packed,out,6));
    }
    for (unsigned n : {0, 128, 135}) {
        packed[4] = std::byte(n);
        madi::EXPECT!(!mojo::rez::expand(packed,out,6));
    }
}
[[=madi::Suite{"disc", "withhold conflicting evidence and mismatched revisions"}]] void names() {
    mojo::catalog::evidence e;
    e.associate(3, "one");
    e.associate(3, "two");
    e.associate(3, "one");
    madi::EXPECT!(e.roles.empty() && e.conflicts.contains(3) && !mojo::catalog::revision("other","revision"));
    std::array<std::byte, 64> field{};
    std::memcpy(field.data(), "sample.max", 10);
    auto yes = mojo::catalog::embedded_name(source(field), 42, true);
    auto no = mojo::catalog::embedded_name(source(field), 42, false);
    madi::EXPECT!(yes && yes->contains("sample.max") && no && no->empty());
}
[[=madi::Suite{"disc", "deterministic REZ table group and codec mutations"}]] void mutations() {
    auto b = fixture();
    auto valid = mojo::rez::directory::open(source(b));
    madi::REQUIRE!(valid);
    auto compressed = std::array<std::byte, 16>{std::byte{1}, {}, {}, {}, std::byte{129}, std::byte{65}};
    std::uint32_t state = 42;
    unsigned rejected[3]{};
    for (unsigned k = 0; k < 30000; ++k) {
        state = 1664525u * state + 1013904223u;
        unsigned kind = k % 3;
        auto &v = kind == 0 ? b[6148 + state % 8] : kind == 1 ? b[2048 + state % 4] : compressed[state % 6];
        auto old = v;
        v ^= std::byte((state >> 16) | 1);
        auto trial = [&]() -> unsigned {
            if (!kind) {
                auto d = mojo::rez::directory::open(source(b));
                return d ? 0 : 1 + unsigned(d.error().code);
            }
            if (kind == 1) {
                auto group = valid->children(valid->slots[0], 100);
                return group ? 0 : 1 + unsigned(group.error().code);
            }
            std::array<std::byte, 32> out{};
            auto r = mojo::rez::expand(compressed, out, 32);
            return r ? 0 : 1 + unsigned(r.error().code);
        };
        auto result = trial();
        if (result != trial()) {
            madi::EXPECT!(false);
            return;
        }
        rejected[kind] += result != 0;
        v = old;
    }
    madi::EXPECT!(rejected[0] && rejected[1] && rejected[2]);
}
[[=madi::Suite{"disc", "reject invalid child extents and overlapping trailer recursion"}]] void nested() {
    auto b = fixture();
    auto d = mojo::rez::directory::open(source(b));
    madi::REQUIRE!(d);
    auto put = [&](unsigned at, unsigned v) { std::memcpy(b.data() + at, &v, 4); };
    put(2068, 4096);
    put(2076, 19 | (2048u << 16));
    std::string log;
    auto w_sink = [&](bytes data) -> result<void> {
        log += text_view(data);
        return {};
    };
    report_text w(w_sink, {true});
    mojo::catalog::evidence e;
    mojo::catalog::inventory inv{w, *d, e};
    inv.remaining = 100;
    madi::REQUIRE!(inv.run() && w.finish());
    madi::EXPECT!(w.issues==1 && log.contains("INVALID") && log.contains("RESOURCE_0052_CHILD_001"));
}
}
