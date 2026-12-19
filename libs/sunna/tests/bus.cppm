export module sunna_tests.bus;
import std;
import madi;
import sunna;
import sunna_fixture.meter;

namespace sunna_tests::bus {
using sunna::usec;

struct pair_fixture {
    sunna::memory_bus bus;
    sunna::bus_endpoint a, b;
    explicit pair_fixture(const sunna::bus_config &c)
        : bus(c), a(*bus.attach()), b(*bus.attach()) {}
};

std::array<std::byte, 8> tagged(std::uint64_t n) { return std::bit_cast<std::array<std::byte, 8>>(n); }

std::vector<std::uint64_t> run(pair_fixture &f, std::uint64_t count, usec gap, std::size_t body = 0) {
    std::vector<std::uint64_t> got;
    std::vector<std::byte> extra(body);
    auto drain = [&] {
        f.b.receive([&](const sunna::datagram_view &d) noexcept {
            got.push_back(std::bit_cast<std::uint64_t>(*reinterpret_cast<const std::array<std::byte, 8> *>(d.bytes.data())));
        }, 1u << 20);
    };
    for (std::uint64_t i = 0; i < count; ++i) {
        auto t = tagged(i);
        (void)f.a.send(f.b.local_address(), t, extra);
        f.bus.advance(gap);
        drain();
    }
    while (auto next = f.bus.next_delivery()) {
        f.bus.advance_to(*next);
        drain();
    }
    return got;
}
}

export namespace sunna_tests::bus {
[[=madi::Suite{"bus","meter separates rejected, lost, duplicated and delivered bytes"}]]
void metered() {
    sunna::memory_bus bus({.max_nodes=2,.link={.duplicate_ppm=1000000}});
    meter<2> ledger;
    auto a=ledger.bind(*bus.attach()), b=ledger.bind(*bus.attach());
    auto send=[&](auto &data) {return a.send(b.local_address(),{},data);};
    std::array<std::byte,sunna::proto::path_mtu+1> big{};
    std::array<std::byte,31> small{};
    madi::REQUIRE!(!send(big) && send(small));
    madi::REQUIRE!(bus.set_path(0,1,{.loss_ppm=1000000}) && send(small));
    bus.advance(sunna::usec{5000});
    auto n=b.receive([](const auto &) noexcept {},10);
    auto &c=ledger.route[0][1];
    madi::EXPECT!(c.balanced() && c.attempts==3 && c.accepted==2 && c.bytes==62);
    madi::EXPECT!(n==2 && c.received==2 && c.delivered==62 && bus.stats().lost==1);
}
[[=madi::Suite{"bus", "delivers in time order"}]] void time_order() {
    pair_fixture f{{.seed = 3, .link = {.latency = usec{2000}, .jitter = usec{3000}}}};
    std::vector<usec> arrivals;
    std::vector<std::uint64_t> order;
    for (std::uint64_t i = 0; i < 200; ++i) {
        auto t = tagged(i);
        madi::REQUIRE_MATCH!(f.a.send(f.b.local_address(), t, {}), {.value});
        f.bus.advance(usec{100});
    }
    while (auto next = f.bus.next_delivery()) {
        f.bus.advance_to(*next);
        f.b.receive([&](const sunna::datagram_view &) noexcept { arrivals.push_back(f.bus.now()); }, 1000);
    }
    madi::EXPECT!(arrivals.size() == 200u);
    madi::EXPECT!(std::ranges::is_sorted(arrivals));
    // Jitter larger than the send gap must reorder some datagrams.
    const auto got = run(f, 200, usec{100});
    madi::EXPECT!(!std::ranges::is_sorted(got));
}

[[=madi::Suite{"bus", "zero latency is in order"}]] void fifo() {
    pair_fixture f{{}};
    const auto got = run(f, 500, usec{0});
    madi::EXPECT!(got.size() == 500u);
    madi::EXPECT!(std::ranges::is_sorted(got));
}

[[=madi::Suite{"bus", "same seed replays exactly"}]] void replay() {
    const sunna::bus_config c{.seed = 42,
                              .link = {.loss_ppm = 50'000, .latency = usec{1000}, .jitter = usec{4000},
                                       .reorder_ppm = 100'000, .duplicate_ppm = 30'000}};
    pair_fixture x{c}, y{c};
    const auto gx = run(x, 2000, usec{250}, 100);
    const auto gy = run(y, 2000, usec{250}, 100);
    madi::EXPECT!(gx == gy);
    madi::EXPECT!(x.bus.trace() == y.bus.trace());
    madi::EXPECT!(x.bus.stats().lost == y.bus.stats().lost);

    auto c2 = c;
    c2.seed = 43;
    pair_fixture z{c2};
    (void)run(z, 2000, usec{250}, 100);
    madi::EXPECT!(z.bus.trace() != x.bus.trace());
}

[[=madi::Suite{"bus", "bernoulli loss rate"}]] void loss() {
    pair_fixture f{{.seed = 7, .link = {.loss_ppm = 100'000}}};
    const auto got = run(f, 20'000, usec{10});
    const auto lost = f.bus.stats().lost;
    madi::EXPECT!(got.size() + lost == 20'000u);
    madi::EXPECT!(lost > 1'700u);
    madi::EXPECT!(lost < 2'300u);
}

[[=madi::Suite{"bus", "burst loss clusters"}]] void bursts() {
    // Same long-run loss rate (~10%), with and without bursts: bursts give longer runs.
    auto longest_run = [](const std::vector<std::uint64_t> &got) {
        std::uint64_t longest = 0, prev = 0;
        bool first = true;
        for (auto v : got) {
            if (!first)
                longest = std::max(longest, v - prev - 1);
            prev = v;
            first = false;
        }
        return longest;
    };
    pair_fixture uniform{{.seed = 11, .link = {.loss_ppm = 100'000}}};
    pair_fixture bursty{{.seed = 11,
                         .link = {.burst_enter_ppm = 11'000, .burst_exit_ppm = 100'000, .burst_loss_ppm = sunna::ppm}}};
    const auto u = run(uniform, 20'000, usec{10});
    const auto b = run(bursty, 20'000, usec{10});
    madi::EXPECT!(longest_run(b) > 2 * longest_run(u));
}

[[=madi::Suite{"bus", "bandwidth and queue"}]] void bandwidth() {
    pair_fixture f{{.link = {.bytes_per_second = 1'000'000, .queue_bytes = 20'000}}};
    std::vector<std::byte> body(992);
    for (std::uint64_t i = 0; i < 100; ++i) {
        auto t = tagged(i);
        madi::REQUIRE_MATCH!(f.a.send(f.b.local_address(), t, body), {.value});
    }
    madi::EXPECT!(f.bus.stats().queue_drops >= 75u);
    madi::EXPECT!(f.bus.stats().queue_drops <= 85u);
    usec last{0};
    while (auto next = f.bus.next_delivery()) {
        f.bus.advance_to(*next);
        f.b.receive([&](const sunna::datagram_view &) noexcept { last = f.bus.now(); }, 1000);
    }
    madi::EXPECT!(last >= usec{15'000});
    madi::EXPECT!(last <= usec{25'000});
}

[[=madi::Suite{"bus", "partition window"}]] void partition() {
    pair_fixture f{{}};
    madi::REQUIRE_MATCH!(f.bus.partition(0, 1, usec{1'000}, usec{2'000}), {.value});
    const auto got = run(f, 30, usec{100}); // sends at t = 0, 100, ..., 2900
    madi::EXPECT!(got.size() == 20u);
    madi::EXPECT!(std::ranges::find(got, 15u) == got.end());
    madi::EXPECT!(f.bus.stats().partition_drops == 10u);
}

[[=madi::Suite{"bus", "duplicates"}]] void duplicates() {
    pair_fixture f{{.seed = 5, .link = {.duplicate_ppm = 200'000}}};
    const auto got = run(f, 1000, usec{50});
    madi::EXPECT!(got.size() == 1000u + f.bus.stats().duplicated);
    madi::EXPECT!(f.bus.stats().duplicated > 120u);
}

[[=madi::Suite{"bus", "limits"}]] void limits() {
    pair_fixture f{{.max_nodes = 2, .capacity = 8}};
    madi::EXPECT_MATCH!(f.bus.attach(), {.error: sunna::error::capacity_exhausted});
    std::vector<std::byte> big(sunna::memory_bus::slot_bytes + 1);
    madi::EXPECT_MATCH!(f.a.send(f.b.local_address(), big, {}), {.error: sunna::error::datagram_too_large});
    for (std::uint64_t i = 0; i < 10; ++i) {
        auto t = tagged(i);
        (void)f.a.send(f.b.local_address(), t, {});
    }
    madi::EXPECT!(f.bus.stats().overflow == 2u);
    (void)f.a.send(sunna::address::bus_node(9), tagged(0), {});
    madi::EXPECT!(f.bus.stats().unroutable == 1u);
    madi::EXPECT_MATCH!(f.bus.set_link(0, 5, {}), {.error: sunna::error::invalid_argument});
}

[[=madi::Suite{"bus", "effects"}]] void effects() {
    pair_fixture f{{}};
    std::array<std::byte, 8> buf{};
    madi::EXPECT_EFFECTS!(f.a.send(f.b.local_address(), buf, buf),
                          madi::forbid{madi::allocate, madi::io, madi::blocking, madi::throws});
    madi::EXPECT_EFFECTS!(f.b.receive([](const sunna::datagram_view &) noexcept {}, 8),
                          madi::forbid{madi::allocate, madi::io, madi::blocking, madi::throws});
}
}
