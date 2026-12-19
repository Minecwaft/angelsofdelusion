export module norma_tests.iso9660;
import std;
import norma.report;
import madi;
import norma_fixtures;
export namespace norma_tests::test_iso9660 {
using namespace norma;
[[=madi::Suite{"iso", "nested files versions and extents"}]] void files() {
    auto b = fixtures::iso();
    auto d = disc::from(source(b));
    madi::REQUIRE!(d);
    auto v = iso9660::mount(*d);
    madi::REQUIRE!(v);
    auto h = v->find("/sub\\a.bin");
    madi::REQUIRE!(h && v->find("SUB/A.BIN;1")==*h && !v->find("../sub"));
    auto s = v->open(*h);
    madi::REQUIRE!(s && s->length()==2050);
    auto a = s->load<3>(2047);
    madi::EXPECT!(a && text_view(*a)=="end");
    auto other = iso9660::mount(*d);
    madi::EXPECT!(other && !other->open(*h));
    madi::EXPECT!(!v->find("B") && v->find("B.;2"));
}
[[=madi::Suite{"iso", "inconsistent records and budgets"}]] void reject() {
    auto b = fixtures::iso();
    auto d = disc::from(source(b));
    madi::REQUIRE!(d);
    madi::EXPECT!(!iso9660::mount(*d,limits{.depth=1}));
    b[16 * 2048 + 87] = std::byte{};
    madi::EXPECT!(!iso9660::mount(*d));
}
}

export namespace norma_tests::test_iso9660 {
[[=madi::Suite{"iso", "directory cycles and broken continuations fail before publication"}]] void cycles() {
    for (unsigned mode = 0; mode < 4; ++mode) {
        auto b = fixtures::iso();
        if (mode == 0) {
            fixtures::put(b, 18 * 2048 + 68 + 2, 18);
            fixtures::put(b, 18 * 2048 + 68 + 6, 18, 4, true);
        }
        if (mode == 1)
            b[20 * 2048 + 40] = std::byte{};
        if (mode == 2)
            b[18 * 2048 + 68 + 26] = std::byte{1};
        if (mode == 3)
            b[17 * 2048] = std::byte{2};
        auto d = disc::from(source(b));
        madi::REQUIRE!(d);
        reader_stats stats;
        madi::EXPECT!(!iso9660::mount(*d,{}, {},&stats) && stats.validation_failures==1);
    }
}
}

export namespace norma_tests::test_iso9660 {
static_assert(iso_path<"SUB/B.;1">.parts[1].key == iso_path<"b">.parts[0].key);
[[=madi::Suite{"iso", "prepared literals and transactional resolution"}]] void literals() {
    auto b = fixtures::iso();
    auto d = disc::from(source(b));
    auto v = iso9660::mount(*d);
    madi::REQUIRE!(v);
    auto handles = v->resolve(asset_set<"/./sub\\a.bin", "B;2">);
    madi::REQUIRE!(handles);
    madi::EXPECT!(v->find("SUB/A.BIN;1")==(*handles)[0] && v->find("b.;2")==(*handles)[1]);
    auto bad = v->resolve(asset_set<"SUB/A.BIN", "b", "B;2">);
    madi::EXPECT!(!bad && bad.error().record==1 && bad.error().code==error_code::ambiguous_name);
}
}

export namespace norma_tests::test_iso9660 {
[[=madi::Suite{"iso", "indexes preserve versions and compare names even under forced collisions"}]] void
    indexes() {
    auto data = fixtures::iso();
    auto d = disc::from(source(data));
    auto base = iso9660::mount(*d);
    for (size mask : {0ull, ~0ull}) {
        mount_options options{lookup_policy::hashed, mask};
        reader_stats stats;
        auto v = iso9660::mount_indexed(*d, options, {}, &stats);
        madi::REQUIRE!(v && v->index_bytes()>=64);
        for (auto path : {"SUB", "SUB/A.BIN", "/B;1", "b.;2", "B", "absent", "SUB/no", "../x"}) {
            auto a = v->find(path), b = base->find(path);
            madi::EXPECT!(a && b ? a->slot==b->slot : !a && !b && a.error().code==b.error().code);
        }
        auto r = v->resolve(asset_set<"SUB/A.BIN", "b;1">);
        madi::EXPECT!(r && !base->stat((*r)[0]));
        limits lim;
        lim.metadata = unsigned(stats.metadata_bytes - 1);
        madi::EXPECT!(!iso9660::mount_indexed(*d,options,lim));
    }
}
}

export namespace norma_tests::test_iso9660 {
[[=madi::Suite{"iso", "path table coverage mirrors parent numbers padding and containment"}]] void verify() {
    auto b = fixtures::tables();
    auto d = disc::from(source(b));
    auto fs = iso9660::mount(*d);
    madi::REQUIRE!(fs && verify_path_tables(*fs)==4u);
    for (auto pos :
         {20480 + 9, 20480 + 16, 20480 + 12, 20480 + 18, 13 * 2048 + 21, 16 * 2048 + 132, 16 * 2048 + 140}) {
        b[pos] ^= std::byte{64};
        madi::EXPECT!(!verify_path_tables(*fs));
        b[pos] ^= std::byte{64};
    }
    fixtures::put(b, 16 * 2048 + 144, 0);
    fixtures::put(b, 16 * 2048 + 152, 0);
    madi::EXPECT!(verify_path_tables(*fs)==2u);
    fixtures::put(b, 16 * 2048 + 132, 20);
    fixtures::put(b, 16 * 2048 + 136, 20, 4, true);
    madi::EXPECT!(!verify_path_tables(*fs));
}
[[=madi::Suite{"iso", "fingerprints sample metadata across physical encodings"}]] void sampled() {
    auto b = fixtures::iso();
    auto raw = fixtures::raw(b, 2);
    auto d = disc::from(source(b)), r = disc::from(source(raw), layout::mode2);
    auto fs = iso9660::mount(*d), other = iso9660::mount(*r);
    madi::
        REQUIRE!(fs && other && verify_path_tables(*fs)==0u && !verify_path_tables(*fs,path_table_policy::require));
    auto initial = fingerprint(*d, *fs), second = fingerprint(*r, *other);
    madi::REQUIRE!(initial && second && *initial==*second && !fingerprint(*d,*other));
    b[23 * 2048] ^= std::byte{1};
    madi::EXPECT!(fingerprint(*d,*fs)==*initial);
    b[16 * 2048 + 40] ^= std::byte{1};
    auto changed = fingerprint(*d, *fs);
    madi::EXPECT!(changed && *changed!=*initial);
}
}

export namespace norma_tests::test_iso9660 {
[[=madi::Suite{"iso", "config and ELF fields influence the versioned sample"}]] void boot_sample() {
    auto b = fixtures::iso();
    auto record = [&](unsigned pos, std::string_view name, unsigned lba, unsigned length) {
        unsigned n = unsigned(33 + name.size() + (name.size() % 2 == 0));
        b[pos] = std::byte(n);
        for (bool big : {false, true}) {
            fixtures::put(b, pos + 2 + 4 * big, lba, 4, big);
            fixtures::put(b, pos + 10 + 4 * big, length, 4, big);
            fixtures::put(b, pos + 28 + 2 * big, 1, 2, big);
        }
        b[pos + 32] = std::byte(name.size());
        fixtures::text(b, pos + 33, name);
        return pos + n;
    };
    auto start = 18 * 2048 + 68;
    std::fill(b.begin() + start, b.begin() + 19 * 2048, std::byte{});
    std::string_view config = "BOOT2=cdrom0:/APP;1\nVER=1";
    auto elf = fixtures::elf();
    auto next = record(start, "SYSTEM.CNF;1", 21, unsigned(config.size()));
    record(next, "APP;1", 22, unsigned(elf.size()));
    fixtures::text(b, 21 * 2048, config);
    std::memcpy(b.data() + 22 * 2048, elf.data(), elf.size());
    auto d = disc::from(source(b));
    auto fs = iso9660::mount(*d);
    auto first = fingerprint(*d, *fs);
    madi::REQUIRE!(first && first->components==7);
    for (unsigned pos : {unsigned(21 * 2048 + config.size() - 1), 22u * 2048 + 24}) {
        b[pos] ^= std::byte{1};
        auto changed = fingerprint(*d, *fs);
        madi::EXPECT!(changed && *changed!=*first);
        b[pos] ^= std::byte{1};
    }
    b[22 * 2048] = std::byte{};
    madi::EXPECT!(!fingerprint(*d,*fs));
}
}
