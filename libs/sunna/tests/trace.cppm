export module sunna_tests.trace;
import std;
import madi;
import sunna;

namespace sunna_tests::trace {
using sunna::usec;
using sunna::trace_kind;
using host_t = sunna::host<sunna::bus_endpoint>;

struct recorder {
    std::array<std::uint32_t, 32> counts{};
    sunna::trace_event last{};
    inline void on_trace(const sunna::trace_event &e) noexcept {
        counts[std::to_underlying(e.kind) & 31] += 1;
        last = e;
    }
    std::uint32_t operator[](trace_kind k) const noexcept { return counts[std::to_underlying(k) & 31]; }
};
}

export namespace sunna_tests::trace {
[[=madi::Suite{"trace", "kinds describe themselves"}]] void kinds() {
    static_assert(sunna::message(trace_kind::desync) == "a decoded snapshot's hash differed from the server's");
    static_assert(sunna::level_of(trace_kind::io_error) == sunna::trace_level::error);
    static_assert(sunna::level_of(trace_kind::retransmit) == sunna::trace_level::trace);
    static_assert(std::meta::enumerators_of(^^sunna::trace_kind).size() <= 32); // recorder's table
    const sunna::trace_ref none;
    madi::EXPECT!(!none);
    none.on_trace(sunna::trace_event{trace_kind::loss, {}, 0}); // a null reference does nothing
}

[[=madi::Suite{"trace", "host and peer events"}]] void host_events() {
    recorder server_log, client_log;
    sunna::memory_bus bus{{.link = {.loss_ppm = 100'000, .latency = usec{5'000}}}};
    auto server = bus.attach().and_then([&](sunna::bus_endpoint e) {
        return host_t::open(e, sunna::host_config{.trace = sunna::trace_ref::bind(server_log)});
    });
    auto client = bus.attach().and_then([&](sunna::bus_endpoint e) {
        sunna::host_config c{.trace = sunna::trace_ref::bind(client_log)};
        c.accept_incoming = false;
        return host_t::open(e, c);
    });
    madi::REQUIRE!(server.has_value() && client.has_value());
    auto id = client->connect(server->endpoint().local_address(), bus.now());
    madi::REQUIRE!(id.has_value());
    auto ignore = [](const sunna::host_event &) noexcept {};
    std::array<std::byte, 200> payload{};
    for (int ms = 0; ms < 3'000; ++ms) {
        server->service(bus.now(), ignore);
        client->service(bus.now(), ignore);
        if (ms % 5 == 0 && client->connected(*id))
            (void)client->send(*id, 1, sunna::proto::delivery::reliable_ordered, sunna::priority::normal, payload);
        (void)server->flush(bus.now());
        (void)client->flush(bus.now());
        bus.advance(usec{1'000});
    }
    madi::EXPECT!(client_log[trace_kind::connected] == 1u && server_log[trace_kind::connected] == 1u);
    madi::EXPECT!(client_log[trace_kind::retransmit] > 0u);
    madi::EXPECT!(client_log[trace_kind::retransmit] == client->stats(*id).value_or({}).retransmits);
    (void)client->disconnect(*id, 77);
    for (int ms = 0; ms < 2'000; ++ms) {
        server->service(bus.now(), ignore);
        client->service(bus.now(), ignore);
        (void)server->flush(bus.now());
        (void)client->flush(bus.now());
        bus.advance(usec{1'000});
    }
    madi::EXPECT!(server_log[trace_kind::disconnected] == 1u);
    madi::EXPECT!(server_log.last.kind == trace_kind::disconnected && server_log.last.value == 77u);
}

[[=madi::Suite{"trace", "stats are listed by reflection"}]] void stats() {
    sunna::peer_stats s{};
    s.retransmits = 4;
    s.losses = 3;
    std::size_t fields = 0;
    std::uint64_t sum = 0;
    sunna::for_each_stat(s, [&](std::string_view name, const auto &value) {
        ++fields;
        if constexpr (std::integral<std::remove_cvref_t<decltype(value)>>) {
            sum += value;
            if (name == "retransmits")
                madi::EXPECT!(value == 4u);
        }
    });
    constexpr std::size_t declared =
        std::meta::nonstatic_data_members_of(^^sunna::peer_stats, std::meta::access_context::current()).size();
    madi::EXPECT!(fields == declared);
    madi::EXPECT!(sum == 7u);
}

}
