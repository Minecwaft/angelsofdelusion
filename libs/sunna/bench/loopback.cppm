export module sunna_bench.loopback;
import std;
import madi.bench;
import sunna;

export namespace sunna_bench::loopback {
struct milestones {
    using timer=std::chrono::steady_clock;
    timer::time_point delivered{};
    bool observe{};
    void delivery(bool done) noexcept {
        if(observe && done && delivered==timer::time_point{}) delivered=timer::now();
    }
};
template<class Link> bool sample(std::string_view library,Link &link,auto messages,auto image) {
    using timer=milestones::timer;
    if(!link.ready) return false;
    link.observe=true;
    for(unsigned size:{128,32768}) for(unsigned i=0;i<=31;++i) {
        link.delivered={};
        auto start=timer::now();
        if(size==128) messages(link); else image(link);
        auto complete=timer::now();
        if(link.incomplete || link.delivered<start) return false;
        auto ns=[&](auto end){return std::chrono::duration_cast<std::chrono::nanoseconds>(end-start).count();};
        if(i) std::println("{},{},{},{},{}",library,size,i,ns(link.delivered),ns(complete));
    }
    return true;
}
}
namespace sunna_bench::loopback {
using host_t = sunna::host<sunna::rio_endpoint>;

struct link : milestones {
    std::optional<host_t> server, client;
    sunna::peer_id c2s{}, s2c{};
    std::size_t messages = 0, bytes = 0;
    bool ready = false, incomplete = false;

    ~link() {
        if (!ready || incomplete) std::println("INCOMPLETE loopback");
    }
    link() {
        auto se = sunna::rio_endpoint::open({.bind = sunna::address::loopback_v4(0)});
        auto ce = sunna::rio_endpoint::open({.bind = sunna::address::loopback_v4(0)});
        if (!se || !ce)
            return;
        auto s = host_t::open(std::move(*se));
        auto c = host_t::open(std::move(*ce), {.accept_incoming = false});
        if (!s || !c)
            return;
        server.emplace(std::move(*s));
        client.emplace(std::move(*c));
        auto id = client->connect(server->endpoint().local_address(), sunna::now());
        if (!id)
            return;
        c2s = *id;
        bool accepted = false;
        for (int spin = 0; spin < 1'000'000 && !(accepted && client->connected(c2s)); ++spin) {
            server->service(sunna::now(), [&](const sunna::host_event &e) noexcept {
                match (e) {
                    case {sunna::connected_event: const auto &c} => {
                        s2c = c.peer;
                        accepted = true;
                    }
                    case _ => {}
                };
            });
            client->service(sunna::now(), [](const sunna::host_event &) noexcept {});
            (void)server->flush(sunna::now());
            (void)client->flush(sunna::now());
        }
        ready = accepted && client->connected(c2s);
    }
    // Delivered messages and bytes, counted into the fixture.
    auto counter() noexcept {
        return [this](const sunna::host_event &e) noexcept {
            match (e) {
                case {sunna::message_event: const auto &m} => {
                    ++messages;
                    bytes += m.bytes.size();
                }
                case _ => {}
            };
        };
    }
    static constexpr auto ignore = [](const sunna::host_event &) noexcept {};
    std::uint32_t in_flight(host_t &h, sunna::peer_id id) noexcept {
        const auto s = h.stats(id);
        return s ? s.value_or(sunna::peer_stats{}).frames_in_flight : 0;
    }
};
}

export namespace sunna_bench::loopback {
[[=madi::bench::Benchmark{"loopback", "unreliable 64B x64"}, =madi::bench::throughput{.items = 64, .bytes = 64 * 64}]]
void unreliable(link &l) noexcept {
    if (!l.ready)
        return;
    static constexpr std::array<std::byte, 64> m{};
    for (int i = 0; i < 64; ++i)
        (void)l.client->send(l.c2s, 0, sunna::proto::delivery::sequenced, sunna::priority::normal, m);
    (void)l.client->flush(sunna::now());
    l.messages = 0;
    for (int spin = 0; spin < 50'000 && l.messages < 64; ++spin) {
        l.server->service(sunna::now(), l.counter());
        (void)l.server->flush(sunna::now());
    }
    l.client->service(sunna::now(), link::ignore);
    l.incomplete |= l.messages != 64;
    madi::bench::do_not_optimize!(l.messages);
}

[[=madi::bench::Benchmark{"loopback", "reliable 128B x64"}, =madi::bench::throughput{.items = 64, .bytes = 64 * 128}]]
void reliable(link &l) noexcept {
    if (!l.ready)
        return;
    static constexpr std::array<std::byte, 128> m{};
    for (int i = 0; i < 64; ++i)
        (void)l.client->send(l.c2s, 1, sunna::proto::delivery::reliable_ordered, sunna::priority::normal, m);
    (void)l.client->flush(sunna::now());
    l.messages = 0;
    for (int spin = 0; spin < 50'000; ++spin) {
        l.server->service(sunna::now(), l.counter());
        l.delivery(l.messages>=64);
        (void)l.server->flush(sunna::now()); // acknowledgements
        l.client->service(sunna::now(), link::ignore);
        (void)l.client->flush(sunna::now());
        if (l.messages >= 64 && l.in_flight(*l.client, l.c2s) == 0)
            break;
        if (spin + 1 == 50'000) l.incomplete = true;
    }
    l.incomplete |= l.messages != 64;
    madi::bench::do_not_optimize!(l.messages);
}

[[=madi::bench::Benchmark{"loopback", "snapshot 32KiB"}, =madi::bench::throughput{.items = 1, .bytes = 32 * 1024}]]
void snapshot(link &l) noexcept {
    if (!l.ready)
        return;
    static const std::vector<std::byte> snap(32 * 1024, std::byte{0x33});
    (void)l.server->send(l.s2c, 2, sunna::proto::delivery::reliable_ordered, sunna::priority::bulk, snap);
    (void)l.server->flush(sunna::now());
    l.bytes = 0;
    for (int spin = 0; spin < 50'000; ++spin) {
        l.client->service(sunna::now(), l.counter());
        l.delivery(l.bytes>=snap.size());
        (void)l.client->flush(sunna::now());
        l.server->service(sunna::now(), link::ignore);
        (void)l.server->flush(sunna::now());
        if (l.bytes >= snap.size() && l.in_flight(*l.server, l.s2c) == 0)
            break;
        if (spin + 1 == 50'000) l.incomplete = true;
    }
    l.incomplete |= l.bytes != 32768;
    madi::bench::do_not_optimize!(l.bytes);
}
inline bool sample_sunna() {
    link l;
    return sample("sunna",l,reliable,snapshot);
}
}
