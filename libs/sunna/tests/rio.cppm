export module sunna_tests.rio;
import std;
import madi;
import madi.bench;
import sunna;

namespace sunna_tests::rio {
using sunna::usec;

template <class T> std::span<const std::byte> bytes_of(const T &v) {
    return std::as_bytes(std::span<const T, 1>(&v, 1));
}
// Receives on e until `want` datagrams arrived or the spin bound is reached.
std::vector<std::vector<std::byte>> collect(sunna::rio_endpoint &e, std::size_t want, sunna::address *from = nullptr) {
    std::vector<std::vector<std::byte>> got;
    for (int spin = 0; spin < 2'000'000 && got.size() < want; ++spin)
        e.receive([&](const sunna::datagram_view &v) noexcept {
            got.emplace_back(v.bytes.begin(), v.bytes.end());
            if (from)
                *from = v.from;
        }, 64);
    return got;
}
}

export namespace sunna_tests::rio {
[[=madi::Suite{"rio","allocation failures unwind before opening sockets"}]] void allocation_failures() {
    for (unsigned pass=0; pass<2; ++pass)
        for (unsigned n=1; n<=5; ++n) {
            auto r = [n] {
                madi::bench::fail_nothrow fail(n);
                return sunna::rio_endpoint::open();
            }();
            madi::EXPECT_MATCH!(r, {.error: sunna::error::allocation_failed});
        }
}

[[=madi::Suite{"rio", "config validation"}]] void config() {
    madi::EXPECT_MATCH!(sunna::validate(sunna::rio_config{}), {.value});
    madi::EXPECT_MATCH!(sunna::validate(sunna::rio_config{.bind = sunna::address::bus_node(0)}),
                        {.error: sunna::error::invalid_argument});
    madi::EXPECT_MATCH!(sunna::validate(sunna::rio_config{.receive_slots = 8}), {.error: sunna::error::invalid_argument});
    madi::EXPECT_MATCH!(sunna::validate(sunna::rio_config{.send_slots = 1u << 20}), {.error: sunna::error::invalid_argument});
    static_assert(sunna::datagram_endpoint<sunna::rio_endpoint>);
}

[[=madi::Suite{"socket", "rio loopback datagrams"}, =madi::tag{"socket"}]] void loopback() {
    auto a = sunna::rio_endpoint::open({.bind = sunna::address::loopback_v4(0), .receive_slots = 64, .send_slots = 64});
    auto b = sunna::rio_endpoint::open({.bind = sunna::address::loopback_v4(0), .receive_slots = 64, .send_slots = 64});
    madi::REQUIRE!(a.has_value() && b.has_value());
    madi::EXPECT!(a->local_address().port != 0);
    madi::EXPECT!(a->local_address() != b->local_address());

    for (std::uint32_t i = 0; i < 32; ++i) {
        std::array<std::byte, 300> body{};
        body.fill(static_cast<std::byte>(i));
        madi::REQUIRE_MATCH!(a->send(b->local_address(), bytes_of(i), body), {.value});
    }
    madi::REQUIRE_MATCH!(a->flush(), {.value});
    sunna::address from{};
    const auto got = collect(*b, 32, &from);
    madi::REQUIRE!(got.size() == 32u);
    madi::EXPECT!(from == a->local_address());
    std::vector<std::uint32_t> seen;
    for (const auto &d : got) {
        madi::REQUIRE!(d.size() == 304u);
        std::uint32_t i = 0;
        std::memcpy(&i, d.data(), 4);
        seen.push_back(i);
        madi::EXPECT!(d[4] == static_cast<std::byte>(i) && d[303] == static_cast<std::byte>(i));
    }
    std::ranges::sort(seen);
    for (std::uint32_t i = 0; i < 32; ++i)
        madi::EXPECT!(seen[i] == i);

    // A full-size datagram passes; one byte more is refused before reaching the socket.
    std::vector<std::byte> full(sunna::proto::path_mtu, std::byte{0x5A});
    madi::EXPECT_MATCH!(b->send(a->local_address(), {}, full), {.value});
    madi::EXPECT_MATCH!(b->send(a->local_address(), bytes_of(std::uint8_t{1}), full), {.error: sunna::error::datagram_too_large});
    madi::REQUIRE_MATCH!(b->flush(), {.value});
    const auto back = collect(*a, 1);
    madi::REQUIRE!(back.size() == 1u);
    madi::EXPECT!(back[0] == full);

    // Many more sends than slots: backpressure until flush() reclaims completed slots.
    std::size_t accepted = 0, refused = 0;
    for (int i = 0; i < 200; ++i) {
        auto r = a->send(b->local_address(), bytes_of(i), {});
        if (r)
            ++accepted;
        else {
            madi::EXPECT_MATCH!(r, {.error: sunna::error::backpressure});
            ++refused;
            madi::REQUIRE_MATCH!(a->flush(), {.value});
        }
    }
    madi::REQUIRE_MATCH!(a->flush(), {.value});
    madi::EXPECT!(refused > 0u);
    madi::EXPECT!(accepted + refused == 200u);
    (void)collect(*b, accepted);
    const auto sa = a->stats();
    madi::EXPECT!(sa.send_errors == 0u);
    madi::EXPECT!(sa.send_full == refused);
    madi::EXPECT!(b->stats().receive_errors == 0u);
}

[[=madi::Suite{"socket", "rio segmented sends"}, =madi::tag{"socket"}]] void segmented() {
    auto a = sunna::rio_endpoint::open({.bind = sunna::address::loopback_v4(0)});
    auto b = sunna::rio_endpoint::open({.bind = sunna::address::loopback_v4(0)});
    auto c = sunna::rio_endpoint::open({.bind = sunna::address::loopback_v4(0)});
    madi::REQUIRE!(a.has_value() && b.has_value() && c.has_value());
    const auto make = [](std::uint32_t i, std::size_t size) {
        std::vector<std::byte> d(size, static_cast<std::byte>(i));
        std::memcpy(d.data(), &i, 4);
        return d;
    };
    for (std::uint32_t i = 0; i < 100; ++i)
        madi::REQUIRE_MATCH!(a->send(b->local_address(), {}, make(i, sunna::proto::datagram_budget)), {.value});
    madi::REQUIRE_MATCH!(a->send(b->local_address(), {}, make(100, 300)), {.value});
    madi::REQUIRE_MATCH!(a->send(c->local_address(), {}, make(101, sunna::proto::datagram_budget)), {.value});
    madi::REQUIRE_MATCH!(a->flush(), {.value});
    const auto at_b = collect(*b, 101);
    const auto at_c = collect(*c, 1);
    madi::REQUIRE!(at_b.size() == 101u && at_c.size() == 1u);
    std::vector<bool> seen(101);
    for (const auto &d : at_b) {
        std::uint32_t i = 0;
        std::memcpy(&i, d.data(), 4);
        madi::REQUIRE!(i <= 100u);
        madi::EXPECT!(d == make(i, i == 100 ? 300 : sunna::proto::datagram_budget));
        seen[i] = true;
    }
    madi::EXPECT!(std::ranges::all_of(seen, std::identity{}));
    madi::EXPECT!(at_c[0] == make(101, sunna::proto::datagram_budget));
    (void)a->flush(); // reclaims the completions
    madi::EXPECT!(a->stats().segmented >= 100u);
    madi::EXPECT!(a->stats().send_errors == 0u);
}

[[=madi::Suite{"socket", "rio address in use"}, =madi::tag{"socket"}]] void in_use() {
    auto a = sunna::rio_endpoint::open({.bind = sunna::address::loopback_v4(0)});
    madi::REQUIRE!(a.has_value());
    madi::EXPECT_MATCH!(sunna::rio_endpoint::open({.bind = a->local_address()}), {.error: sunna::error::address_unavailable});
}

[[=madi::Suite{"socket", "host over rio"}, =madi::tag{"socket"}]] void host() {
    using host_t = sunna::host<sunna::rio_endpoint, sunna::security::aes128_gcm>;
    auto se = sunna::rio_endpoint::open({.bind = sunna::address::loopback_v4(0)});
    auto ce = sunna::rio_endpoint::open({.bind = sunna::address::loopback_v4(0)});
    madi::REQUIRE!(se.has_value() && ce.has_value());
    auto server = host_t::open(std::move(*se));
    madi::REQUIRE!(server.has_value());
    auto client = host_t::open(std::move(*ce), {.accept_incoming = false, .server_key = server->identity()});
    madi::REQUIRE!(client.has_value());
    auto id = client->connect(server->endpoint().local_address(), sunna::now());
    madi::REQUIRE!(id.has_value());
    std::optional<sunna::peer_id> at_server;
    std::inplace_vector<std::byte, 10000> server_got, client_got;
    auto capture = [](auto &dst, std::span<const std::byte> payload) noexcept {
        dst.clear();
        if (payload.size() <= dst.capacity())
            for (auto b : payload) dst.unchecked_push_back(b);
    };
    auto on_server = [&](const sunna::host_event &e) noexcept {
        match (e) {
            case {sunna::connected_event: const auto &c} => { at_server = c.peer; }
            case {sunna::message_event: const auto &m} => { capture(server_got, m.bytes); }
            case _ => {}
        };
    };
    auto on_client = [&](const sunna::host_event &e) noexcept {
        match (e) {
            case {sunna::message_event: const auto &m} => { capture(client_got, m.bytes); }
            case _ => {}
        };
    };
    const auto pump = [&] {
        server->service(sunna::now(), on_server);
        client->service(sunna::now(), on_client);
        (void)server->flush(sunna::now());
        (void)client->flush(sunna::now());
    };
    for (int spin = 0; spin < 2'000'000 && !(client->connected(*id) && at_server); ++spin)
        pump();
    madi::REQUIRE!(client->connected(*id) && at_server.has_value());
    std::vector<std::byte> big(10'000);
    for (std::size_t i = 0; i < big.size(); ++i)
        big[i] = static_cast<std::byte>(i * 7);
    madi::REQUIRE_MATCH!(client->send(*id, 0, sunna::proto::delivery::reliable_ordered, sunna::priority::normal, big), {.value});
    madi::REQUIRE_MATCH!(server->send(*at_server, 0, sunna::proto::delivery::reliable_ordered, sunna::priority::normal,
                                      std::span(big).first(100)),
                         {.value});
    for (int spin = 0; spin < 2'000'000 && (server_got.empty() || client_got.empty()); ++spin)
        pump();
    madi::EXPECT!(std::ranges::equal(server_got, big));
    madi::EXPECT!(std::ranges::equal(client_got, std::span(big).first(100)));
    madi::EXPECT!(client->endpoint().stats().send_errors == 0u);
    madi::EXPECT!(client->endpoint().stats().segmented > 0u); // the 10,000-byte message's fragments

    std::array<std::byte, 200> m{};
    const auto counted = madi::bench::count([&] {
        for (int tick = 0; tick < 60; ++tick) {
            (void)client->send(*id, 1, sunna::proto::delivery::reliable_ordered, sunna::priority::normal, m);
            (void)server->send(*at_server, 1, sunna::proto::delivery::sequenced, sunna::priority::normal, m);
            pump();
        }
    });
    madi::REQUIRE!(counted.has_value());
    madi::EXPECT!(counted->allocations_tracked);
    madi::EXPECT!(counted->allocations == 0u);
    madi::EXPECT!(server->endpoint().stats().receive_errors == 0u);
}
}
