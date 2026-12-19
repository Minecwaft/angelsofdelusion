export module hoshino_tests.dense;
import std;
import hoshino;
import madi;

namespace hoshino_tests::dense {
struct pair_key {
    std::uint32_t a, b;
    bool operator==(const pair_key &) const = default;
};
}

export namespace hoshino_tests::dense {
[[=madi::Suite{"dense", "reservations at bucket boundaries"}]] void failures() {
    using Large=std::array<std::uint64_t,32>;
    auto large=hoshino::bounded_map<unsigned,Large>::open(1025);
    madi::REQUIRE!(large.has_value());
    for(unsigned pass=0;pass<3;++pass) {
        for(unsigned i=0;i<1025;++i) madi::REQUIRE!(large->insert(i,Large{i}));
        madi::EXPECT!(!large->insert(1025,Large{}));
        large->clear();
    }
    using Map = hoshino::bounded_map<unsigned,unsigned>;
    // 13107/13108 and 838860/838861 straddle the 0.8 load limit of 16384 and 2^20 buckets.
    for (unsigned n : {1u,3u,4u,6u,7u,12u,13u,8192u,13107u,13108u,838860u,838861u}) {
        Map moved;
        auto attempt = Map::open(n);
        madi::REQUIRE!(attempt.has_value());
        moved = std::move(*attempt);
        bool ok = true;
        for (unsigned i=0;i<n;++i) ok &= moved.insert(i,i);
        for (unsigned i=0;i<n;++i) ok &= moved.erase(i);
        madi::EXPECT!(ok && moved.size()==0);
        madi::EXPECT!(attempt->size()==0 && !attempt->find(0) && !attempt->insert(0,0));
    }
}

[[=madi::Suite{"dense", "insert stops at capacity and refuses duplicates"}]] void capacity() {
    auto opened = hoshino::bounded_map<std::uint32_t, std::uint32_t>::open(2);
    madi::REQUIRE!(opened.has_value());
    auto map = std::move(*opened);
    madi::EXPECT!(map.insert(1, 10) && map.insert(2, 20));
    madi::EXPECT!(!map.insert(1, 11));
    madi::EXPECT!(!map.insert(3, 30));
    madi::EXPECT!(map.size() == 2 && map.capacity() == 2);
    madi::EXPECT!(map.erase(1) && !map.erase(1));
    madi::EXPECT!(map.insert(3, 30) && map.size() == 2);
}

[[=madi::Suite{"dense", "find, find_mut and find_or agree"}]] void lookups() {
    auto opened = hoshino::bounded_map<std::uint64_t, int>::open(4);
    madi::REQUIRE!(opened.has_value());
    auto map = std::move(*opened);
    (void)map.insert(7, 70);
    madi::EXPECT!(map.find(7) && *map.find(7) == 70);
    madi::EXPECT!(map.find(8) == nullptr && map.find_mut(8) == nullptr);
    if (auto *v = map.find_mut(7))
        *v = 71;
    madi::EXPECT!(map.find_or(7, -1) == 71 && map.find_or(8, -1) == -1);
    map.clear();
    madi::EXPECT!(map.size() == 0 && map.find(7) == nullptr);
}

[[=madi::Suite{"dense", "padding-free struct keys hash by their bytes"}]] void struct_keys() {
    auto opened = hoshino::bounded_map<pair_key, std::uint32_t>::open(64);
    madi::REQUIRE!(opened.has_value());
    auto map = std::move(*opened);
    for (std::uint32_t i = 0; i < 64; ++i)
        madi::EXPECT!(map.insert({i, ~i}, i));
    bool all = true;
    for (std::uint32_t i = 0; i < 64; ++i)
        all = all && map.find_or({i, ~i}, ~0u) == i && !map.find({i, i});
    madi::EXPECT!(all);
}
}
