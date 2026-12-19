export module reisa_tests.memory;
import std;
import madi;
import hoshino;

export namespace reisa_tests::memory {
[[=madi::Suite{"memory", "reservation commits lazily in 64 KiB steps"}]] void lazy_commit() {
    auto r = hoshino::memory::reservation<>::open(16u << 20);
    madi::REQUIRE!(r.has_value());
    madi::EXPECT!(r->reserved() >= (16u << 20));
    madi::EXPECT!(r->committed() == 0u);
    madi::REQUIRE_MATCH!(r->ensure(1), {.value});
    madi::EXPECT!(r->committed() == hoshino::memory::commit_step);
    r->data()[hoshino::memory::commit_step - 1] = std::byte{7}; // committed, writable
    madi::REQUIRE_MATCH!(r->ensure(hoshino::memory::commit_step + 1), {.value});
    madi::EXPECT!(r->committed() == 2 * hoshino::memory::commit_step);
    madi::EXPECT!(r->data()[hoshino::memory::commit_step - 1] == std::byte{7});
}

[[=madi::Suite{"memory", "ensure past the reservation is capacity_exhausted"}]] void over_reserve() {
    auto r = hoshino::memory::reservation<>::open(1u << 16);
    madi::REQUIRE!(r.has_value());
    madi::REQUIRE_MATCH!(r->ensure(r->reserved() + 1), {.error: hoshino::memory::error::capacity_exhausted});
    madi::EXPECT!(r->committed() == 0u);
}

[[=madi::Suite{"memory", "slab elements start zeroed and keep values"}]] void slab_values() {
    auto s = hoshino::memory::slab<std::uint64_t>::open(1u << 20, 3);
    madi::REQUIRE!(s.has_value());
    madi::REQUIRE_MATCH!(s->ensure(100'000), {.value});
    madi::EXPECT!(s->committed() >= 100'000u);
    madi::EXPECT!((*s)[99'999] == 0u);
    for (std::size_t i = 0; i < 100'000; ++i)
        (*s)[i] = i * 3;
    madi::REQUIRE_MATCH!(s->ensure(500'000), {.value});
    madi::EXPECT!((*s)[99'999] == 99'999u * 3);
    madi::EXPECT!((*s)[499'999] == 0u);
    madi::REQUIRE_MATCH!(s->ensure((1u << 20) + 1), {.error: hoshino::memory::error::capacity_exhausted});
}

[[=madi::Suite{"memory", "slab colours shift the first element by 512 bytes"}]] void colour() {
    auto a = hoshino::memory::slab<float>::open(1024, 0);
    auto b = hoshino::memory::slab<float>::open(1024, 1);
    madi::REQUIRE!(a.has_value() && b.has_value());
    const auto pa = reinterpret_cast<std::uintptr_t>(a->data());
    const auto pb = reinterpret_cast<std::uintptr_t>(b->data());
    madi::EXPECT!(pa % 65536u == 0u);
    madi::EXPECT!(pb % 65536u == 512u);
}

[[=madi::Suite{"memory", "decommit returns pages; slab reads zero again"}]] void decommit() {
    auto s = hoshino::memory::slab<int>::open(4096);
    madi::REQUIRE!(s.has_value());
    madi::REQUIRE_MATCH!(s->ensure(4096), {.value});
    (*s)[10] = 5;
    s->decommit_all();
    madi::EXPECT!(s->committed() == 0u);
    madi::REQUIRE_MATCH!(s->ensure(4096), {.value});
    madi::EXPECT!((*s)[10] == 0);
}
[[=madi::Suite{"memory", "large-page reservations commit whole granules and release"}]] void large_pages() {
    for (int round = 0; round < 32; ++round) {
        auto r = std::move(*hoshino::memory::reservation<>::open(7u << 20, true)); // rounds up to 8 MiB when large
        madi::REQUIRE!(r.ensure(3u << 20).has_value());
        madi::EXPECT!(r.committed() >= 3u << 20);
        madi::EXPECT!(r.large_bytes() <= r.committed());
        madi::EXPECT!(r.large_bytes() == 0u || r.committed() % (2u << 20) == 0u);
        auto *p = reinterpret_cast<std::uint32_t *>(r.data());
        for (std::size_t i = 0; i < (3u << 20) / 4; i += 1024)
            p[i] = static_cast<std::uint32_t>(i);
        bool ok = true;
        for (std::size_t i = 0; i < (3u << 20) / 4; i += 1024)
            ok &= p[i] == static_cast<std::uint32_t>(i);
        madi::EXPECT!(ok);
        madi::REQUIRE!(r.ensure(r.reserved()).has_value()); // the last granule is the whole rest
        madi::EXPECT!(r.committed() == r.reserved());
        madi::EXPECT!(!r.ensure(r.reserved() + 1).has_value());
        r.decommit_all(); // a no-op for large granules
    }
}
[[=madi::Suite{"memory", "overflow and transfer of ownership"}]] void overflow() {
    using namespace hoshino::memory;
    madi::EXPECT!(!slab<std::uint64_t>::open(std::numeric_limits<std::size_t>::max()));
    madi::EXPECT!(!reservation<>::open(std::numeric_limits<std::size_t>::max()));
    auto first = slab<int>::open(64);
    madi::REQUIRE!(first && first->ensure(64));
    (*first)[3] = 91;
    auto second = std::move(*first);
    madi::EXPECT!(second[3] == 91);
}
}
