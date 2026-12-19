export module hoshino_tests.shared;
import std;
import hoshino;
import madi;

export namespace hoshino_tests::shared {
enum class mode { normal [[=hoshino::describe{"normal case"}]], strict [[=hoshino::describe{"strict case"}]] };
struct options {
    [[=hoshino::cli::flag{"--mode", "MODE", "checking mode"}]] mode checking{};
    [[=hoshino::cli::flag{"--repeat"}]] unsigned repeat{};
    [[=hoshino::cli::flag{"--verbose"}]] bool verbose{};
};
using member = hoshino::reflection::member_ptr_traits<decltype(&options::checking)>;
static_assert(std::same_as<member::owner, options> && std::same_as<member::field, mode>);
static_assert(hoshino::fixed_string{u8"\u00e9"} == hoshino::fixed_string{"\xc3\xa9"});
static_assert(hoshino::enum_description(mode::strict) == "strict case");
static_assert(hoshino::reflection::enum_name(mode(9), "?") == "?");
static_assert(hoshino::fnv1a_32("hello") == 0x4f9f2cabu);
static_assert(hoshino::fnv1a_64("hello") == 0xa430d84680aabd0bull);
static_assert([] {
    hoshino::fnv64 a, b;
    a.add("ab"); a.add("c");
    b.add("a"); b.add("bc");
    return a.h != b.h;
}());
static_assert(hoshino::clock::ticks_to_ns(6'000'000'001'234ull, 10'000'000) == 600'000'000'123'400ull);
static_assert(hoshino::clock::ticks_to_us(6'000'000'001'234ull, 10'000'000) == 600'000'000'123ull);
static_assert(hoshino::next_generation(~0u) == 1 && hoshino::next_generation(std::uint8_t{255}) == 1);

[[=madi::Suite{"shared", "tail bits and stale handles"}]] void masks() {
    hoshino::bitset<65> mask;
    mask.set(0); mask.set(64);
    madi::EXPECT!(mask.count() == 2 && (~mask).count() == 63);
    unsigned sum{};
    mask.for_each([&](unsigned i){ sum += i; });
    madi::EXPECT!(sum == 64 && !(mask & ~mask).any());
    mask.clear(64);
    madi::EXPECT!(mask == 1u && mask.covers(mask));
    hoshino::slot_pool<int, int, 1> pool;
    const auto id = pool.emplace(17);
    madi::REQUIRE!(id.has_value() && !pool.emplace(18));
    madi::REQUIRE!(pool.erase(*id));
    const auto next = pool.emplace(19);
    madi::REQUIRE!(next && next->slot == id->slot && next->generation != id->generation);
    madi::EXPECT!(!pool.get(*id) && !pool.erase(*id) && *std::as_const(pool).get(*next) == 19);
}

[[=madi::Suite{"shared", "fixed pools reuse the lowest slot and dynamic pools pop their free stack"}]] void pools() {
    hoshino::slot_pool<int, struct fixed_tag, 70> fixed;
    hoshino::handle<struct fixed_tag> ids[70];
    for (int i = 0; i < 70; ++i) ids[i] = *fixed.emplace(i);
    madi::REQUIRE!(fixed.full() && !fixed.emplace(0) && !hoshino::handle<struct fixed_tag>{});
    madi::REQUIRE!(fixed.erase(ids[66]) && fixed.erase(ids[3]));
    madi::EXPECT!(fixed.emplace(100)->slot == 3 && fixed.emplace(101)->slot == 66);
    int sum = 0;
    fixed.for_each([&](auto, int v) { sum += v; });
    madi::EXPECT!(sum == 70 * 69 / 2 - 3 - 66 + 201);
    fixed.clear();
    madi::EXPECT!(fixed.empty() && !fixed.get(ids[0]) && !fixed.at_slot(0));

    auto pool = hoshino::slot_pool<int, struct dyn_tag>::open(3);
    madi::REQUIRE!(pool.has_value());
    auto a = *pool->emplace(1), b = *pool->emplace(2), c = *pool->emplace(3);
    madi::REQUIRE!(a.slot == 0 && b.slot == 1 && c.slot == 2 && !pool->emplace(4));
    madi::REQUIRE!(pool->erase(a) && !pool->erase(a) && !pool->get(a));
    const auto again = *pool->emplace(5);
    madi::EXPECT!(again.slot == 0 && again.generation == a.next().generation && *pool->get(again) == 5);
    std::vector<int> seen;
    pool->for_each([&](auto, int v) { seen.push_back(v); });
    std::ranges::sort(seen);
    madi::EXPECT!(seen == std::vector{2, 3, 5});
}

[[=madi::Suite{"shared", "newest windows wrap, report stale history and match ack-header bits"}]] void sequence_windows() {
    hoshino::sliding_window<511, hoshino::window_anchor::newest> history;
    for (unsigned i=0; i<=512; ++i) history.mark(i);
    madi::EXPECT!(history.words().back() == (~0ull >> 1));
    hoshino::sliding_window<128, hoshino::window_anchor::newest, std::uint16_t> recent;
    using enum hoshino::window_verdict;
    madi::EXPECT!(recent.classify(65530) == fresh && recent.mark(65530) && !recent.mark(65530));
    madi::REQUIRE!(recent.mark(4)); // wraps: 65530 is now 10 behind
    madi::EXPECT!(recent.newest() == 4 && recent.classify(65530) == duplicate && recent.classify(65531) == fresh);
    madi::EXPECT!((recent.words()[0] >> 9) & 1);
    madi::REQUIRE!(recent.mark(200));
    madi::EXPECT!(recent.classify(4) == stale && recent.classify(199) == fresh && recent.classify(200) == duplicate);

    auto ring = hoshino::sliding_window<std::dynamic_extent, hoshino::window_anchor::base>::open(100);
    madi::REQUIRE!(ring && ring->width() == 128);
    madi::EXPECT!(ring->classify(128) == beyond && ring->classify(127) == fresh);
    ring->mark(1);
    madi::EXPECT!(ring->base() == 0 && ring->classify(1) == duplicate);
    ring->mark(0);
    madi::EXPECT!(ring->base() == 2 && ring->classify(0) == duplicate && ring->classify(129) == fresh);
    hoshino::sliding_window<64, hoshino::window_anchor::base> sender;
    sender.mark(0, 0); // limit == base: a sender acknowledges nothing past what it sent
    madi::EXPECT!(sender.base() == 0);
}

[[=madi::Suite{"shared", "heaps order stateful keys, decrease indexed keys and compact"}]] void heaps() {
    std::array<unsigned, 6> cost{50, 10, 40, 30, 20, 60};
    struct by_cost {
        const std::array<unsigned, 6> *cost;
        constexpr bool operator()(unsigned a, unsigned b) const noexcept { return (*cost)[a] < (*cost)[b]; }
    };
    hoshino::binary_heap<unsigned, by_cost, 6, true> open{by_cost{&cost}};
    for (unsigned i = 0; i < 6; ++i) madi::REQUIRE!(open.push_or_decrease(i));
    cost[5] = 1;
    madi::REQUIRE!(open.push_or_decrease(5) && open.size() == 6 && open.contains(5));
    madi::EXPECT!(open.pop() == 5 && !open.contains(5) && open.pop() == 1 && open.pop() == 4);

    auto lazy = hoshino::binary_heap<int>::open(4);
    madi::REQUIRE!(lazy.has_value());
    for (int v : {7, 3, 9, 1}) madi::REQUIRE!(lazy->push(v));
    madi::REQUIRE!(!lazy->push(0));
    lazy->retain([](int v) { return v != 1; });
    madi::EXPECT!(lazy->size() == 3 && lazy->pop() == 3 && lazy->pop() == 7 && lazy->pop() == 9 && lazy->empty());
}

[[=madi::Suite{"shared", "odd ring capacity, reserves, direct drops and repeated wraps"}]] void ring() {
    hoshino::spsc<int, 3> q;
    int v{};
    for (int i = 0; i != 32; ++i) {
        const int batch[]{i, i+1};
        madi::REQUIRE!(q.push(batch, 1) && !q.push(batch) && !q.push({}, 4));
        madi::REQUIRE!(q.push_one(i+2) && !q.push_one(i+3) && q.available() == 3);
        q.drop(2);
        madi::EXPECT!(!q.peek(v, 1));
        madi::EXPECT!(q.peek(v) && v == i+2);
        madi::EXPECT!(q.pop(v) && v == i+2 && !q.pop(v));
    }
}

[[=madi::Suite{"shared", "bounded storage, empty allocation, overflow and unaligned tails"}]] void arrays() {
    using store = hoshino::memory::fixed_array<std::uint64_t>;
    auto zero = store::open(0);
    madi::EXPECT!(zero && zero->size() == 0 && !store::open(~0uz));
    auto src = store::open(3);
    madi::REQUIRE!(src && (*src)[2] == 0);
    auto dst = std::move(*src);
    madi::EXPECT!(src->size() == 0 && dst.size() == 3);
    std::array<std::byte, 262> bytes{}, copy{};
    for (unsigned i = 0; i < bytes.size(); ++i) bytes[i] = std::byte(i);
    for (unsigned n = 0; n <= 257; ++n) {
        copy.fill(std::byte{255});
        hoshino::copy_bytes_avx512(copy.data()+2, bytes.data()+1, n);
        madi::EXPECT!(std::memcmp(copy.data()+2, bytes.data()+1, n) == 0);
        madi::EXPECT!(copy[1] == std::byte{255} && copy[n+2] == std::byte{255});
    }
}

[[=madi::Suite{"shared", "CLI values, duplicates, escaped globs and bounded output"}]] void cli() {
    auto parse = [](auto... args) {
        return hoshino::cli::parse<options>(std::array{args...}, hoshino::cli::read_value{}, true);
    };
    auto a = parse("--mode=strict", "--repeat", "7", "--verbose");
    madi::EXPECT!(a && a->checking == mode::strict && a->repeat == 7 && a->verbose);
    madi::EXPECT!(!parse("--mode=invalid") && !parse("--verbose=") && !parse("--repeat", "7x"));
    madi::EXPECT!(!parse("--repeat") && !parse("--bad") && !parse("--verbose", "--verbose"));
    madi::EXPECT!(hoshino::glob(R"(a*\??)", "abc?x") && !hoshino::glob(R"(a\*)", "ab"));
    char bytes[5]{};
    hoshino::text_buffer out(bytes, 4);
    out.put(42).put(' ').put("abc");
    madi::EXPECT!(out.view() == "42 a" && out.truncated && bytes[4] == 0);
    out.clear();
    madi::EXPECT!(!out.truncated && out.view().empty());
}

[[=madi::Suite{"shared", "strict UTF-8 conversion and invalid affinity"}]] void windows() {
    auto wide = hoshino::win32::widen_utf8("\xc3\xa9");
    madi::EXPECT!(wide && *wide == L"\u00e9");
    wchar_t small[1];
    madi::EXPECT!(!hoshino::win32::widen_utf8("xx", small));
    madi::EXPECT!(!hoshino::win32::widen_utf8("\xc0\x80") && !hoshino::win32::pin_thread(64));
}
}
