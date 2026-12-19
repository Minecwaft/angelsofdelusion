export module sunna_tests.host;
import sunna_fixture.capture;
import std;
import madi;
import madi.bench;
import sunna;

namespace sunna_tests::host {
using sunna::usec;
using sunna::proto::delivery;
using host_t = sunna::host<sunna::bus_endpoint>;

struct record {
    enum class kind { connected, disconnected, failed, message } what;
    sunna::peer_id peer{};
    bool incoming = false;
    sunna::disconnect_cause cause{};
    std::uint32_t reason = 0;
    sunna::error why{};
    std::span<const std::byte> bytes{};
};

struct log {
    capture<record> events;
    void operator()(const sunna::host_event &e) noexcept {
        events.push_back(match (e) -> record {
            case {sunna::connected_event: const auto &c} => record{record::kind::connected, c.peer, c.incoming};
            case {sunna::disconnected_event: const auto &d} => record{record::kind::disconnected, d.peer, false, d.cause, d.reason};
            case {sunna::connect_failed_event: const auto &f} => record{record::kind::failed, f.peer, false, {}, 0, f.why};
            case {sunna::message_event: const auto &m} => record{record::kind::message, m.peer, false, {}, 0, {}, m.bytes};
        });
    }
    std::size_t count(record::kind k) const {
        return static_cast<std::size_t>(std::ranges::count(events, k, &record::what));
    }
    const record *first(record::kind k) const {
        auto it = std::ranges::find(events, k, &record::what);
        return it == events.end() ? nullptr : &*it;
    }
};

// Opening a host on a fresh bus node cannot fail in these tests; an empty result would trap on
// the dereference (Debug assertions) rather than run on.
template <class H = host_t> H make(sunna::memory_bus &bus, sunna::host_config c = {}) {
    auto h = bus.attach().and_then([&](sunna::bus_endpoint e) { return H::open(e, c); });
    madi::EXPECT!(h.has_value());
    return std::move(*h);
}

template <class H> struct basic_net {
    sunna::memory_bus bus;
    std::vector<H> hosts;
    std::vector<log> logs;
    explicit basic_net(const sunna::bus_config &c = {}) : bus(c) {}
    std::size_t add(sunna::host_config c = {}) {
        hosts.push_back(make<H>(bus, c));
        logs.emplace_back();
        return hosts.size() - 1;
    }
    void step(usec dt = usec{1'000}) {
        for (std::size_t i = 0; i < hosts.size(); ++i) {
            hosts[i].service(bus.now(), logs[i]);
            madi::REQUIRE!(!logs[i].events.overflow());
        }
        for (auto &h : hosts)
            (void)h.flush(bus.now());
        bus.advance(dt);
    }
    void run(usec span) {
        const auto until = bus.now() + span;
        while (bus.now() < until)
            step();
    }
    sunna::address addr(std::size_t i) { return hosts[i].endpoint().local_address(); }
};
using net = basic_net<host_t>;
using sealed_t = sunna::host<sunna::bus_endpoint, sunna::security::aes128_gcm>;
using sealed_net = basic_net<sealed_t>;

template <class T> std::span<const std::byte> bytes_of(const T &v) {
    return std::as_bytes(std::span<const T, 1>(&v, 1));
}
std::vector<std::byte> text(std::string_view s) {
    return {reinterpret_cast<const std::byte *>(s.data()), reinterpret_cast<const std::byte *>(s.data() + s.size())};
}

struct attacker {
    sunna::bus_endpoint io;
    void send(const sunna::address &to, sunna::proto::packet_kind kind, std::span<const std::byte> body) {
        sunna::proto::datagram_header h{0, 0, {0}, 0, kind, sunna::proto::flag_checksum, 0};
        h.check = sunna::datagram_checksum(h, body);
        (void)io.send(to, bytes_of(h), body);
    }
    std::vector<std::pair<sunna::proto::packet_kind, std::vector<std::byte>>> drain() {
        std::vector<std::pair<sunna::proto::packet_kind, std::vector<std::byte>>> out;
        io.receive([&](const sunna::datagram_view &v) noexcept {
            sunna::reader r{v.bytes};
            sunna::proto::datagram_header h;
            if (r.read(h))
                out.push_back({h.kind, {r.rest().begin(), r.rest().end()}});
        }, 64);
        return out;
    }
};
sunna::proto::syn_body syn_for(std::uint32_t tag, std::uint64_t salt) {
    return {sunna::proto::magic, sunna::protocol_fingerprint, salt, tag, sunna::proto::version, {}};
}
}

export namespace sunna_tests::host {
[[=madi::Suite{"host","pooled 2000 connections and 32 concurrent map transfers"}]]
void pooled() {
    net n({.max_nodes=2,.capacity=10000});
    sunna::host_config cfg{.max_peers=2000,
        .peer={.max_in_flight=128,.max_datagrams_in_flight=32,.max_message_bytes=131072,
               .unreliable_queue_bytes=2048,.channels=2},.pool=sunna::transport_pool_config{}};
    auto server=n.add(cfg);
    n.logs[server].events = capture<record>(4096, 32 * 131072 + 2000 * 32);
    cfg.accept_incoming=false;
    auto client=n.add(cfg);
    auto& h=n.hosts[client];
    std::array<sunna::peer_id,2000> ids{};
    for(auto& id:ids) {
        auto one=h.connect(n.addr(server),n.bus.now());
        madi::REQUIRE!(one.has_value());
        id=*one;
    }
    n.run(usec{15000});
    madi::REQUIRE!(n.logs[server].count(record::kind::connected)==2000);
    auto idle=h.memory();
    std::println("POOL idle={} peers={}",idle.committed_bytes,idle.active_peers);
    madi::REQUIRE!(idle.active_peers==2000 && idle.committed_bytes<=256ull*1024*1024 && !idle.active_payload_bytes);
    std::vector<std::byte> map(131072,std::byte{73});
    for(auto id:ids) madi::REQUIRE!(h.send(id,0,delivery::sequenced,sunna::priority::normal,
        std::span(map).first(32)).has_value());
    for(unsigned i=0;i<32;++i) madi::REQUIRE!(h.send(ids[i],1,delivery::reliable_ordered,sunna::priority::bulk,map).has_value());
    madi::EXPECT!(!h.send(ids[0],1,delivery::reliable_ordered,sunna::priority::bulk,map));
    n.run(usec{300000});
    unsigned received{};
    for(auto& event:n.logs[server].events) if(std::ranges::equal(event.bytes, map)) ++received;
    madi::EXPECT!(received==32 && n.logs[server].count(record::kind::message)==2032);
    std::println("POOL peak={} rx={}",h.memory().peak_payload_bytes,n.hosts[server].memory().peak_payload_bytes);
    madi::EXPECT!(!h.memory().active_payload_bytes && !n.hosts[server].memory().active_payload_bytes);
}

[[=madi::Suite{"host","sealed address changes require a return trip and preserve the peer generation"}]]
void migrate() {
    sealed_net n;
    const auto server=n.add({.max_peers=1,.allow_migration=true});
    const auto client=n.add({.max_peers=1,.accept_incoming=false,.server_key=n.hosts[server].identity()});
    auto id=n.hosts[client].connect(n.addr(server),n.bus.now());
    madi::REQUIRE!(id.has_value());
    n.run(usec{30000});
    madi::REQUIRE!(n.hosts[client].connected(*id));
    auto fresh=n.bus.attach();
    madi::REQUIRE!(fresh.has_value());
    n.hosts[client].endpoint()=*fresh;
    madi::REQUIRE!(n.bus.set_link(n.hosts[server].endpoint().node(),fresh->node(),
                                   {.latency=usec{380000}}).has_value());
    madi::REQUIRE!(n.hosts[client].send(*id,1,delivery::reliable_ordered,sunna::priority::normal,text("move")).has_value());
    n.step();
    n.step();
    madi::EXPECT!(n.hosts[server].stats().migrations==0 && !n.logs[server].first(record::kind::message));
    n.run(usec{260000});
    madi::REQUIRE!(n.hosts[client].send(*id,1,delivery::reliable_ordered,sunna::priority::normal,text("next")).has_value());
    n.run(usec{150000});
    madi::EXPECT!(n.hosts[server].stats().migrations==1);
    n.run(usec{2500000});
    auto m=n.logs[server].first(record::kind::message);
    madi::REQUIRE!(m && std::ranges::equal(m->bytes, text("move")));
    madi::EXPECT!(n.hosts[server].stats().migrations==1 && n.hosts[client].connected(*id));
    madi::EXPECT!(n.logs[server].count(record::kind::connected)==1);
    // The legitimate client's packets from the new address are probes, never spoofs.
    madi::EXPECT!(n.hosts[server].stats().path_probes>0 && n.hosts[server].stats().spoofed==0);
}
[[=madi::Suite{"host","dedicated pair relay carries the sealed handshake and game traffic"}]]
void relay_path() {
    sealed_net n;
    auto server=n.add({.max_peers=1});
    auto client=n.add({.max_peers=1,.accept_incoming=false,.server_key=n.hosts[server].identity()});
    using Relay=sunna::pair_relay<sunna::bus_endpoint>;
    auto relay=Relay::open(*n.bus.attach(),n.addr(server),n.addr(client));
    madi::REQUIRE!(relay.has_value());
    auto id=n.hosts[client].connect(relay->local_address(),n.bus.now());
    madi::REQUIRE!(id.has_value());
    for(unsigned i=0;i<200;++i) {
        if(i==80) madi::REQUIRE!(n.hosts[client].send(*id,1,delivery::reliable_ordered,sunna::priority::normal,text("relay")).has_value());
        n.step();
        madi::REQUIRE!(relay->service(8).has_value());
    }
    auto m=n.logs[server].first(record::kind::message);
    madi::EXPECT!(m && std::ranges::equal(m->bytes, text("relay")));
}

[[=madi::Suite{"host", "connect and exchange"}]] void exchange() {
    net n;
    const auto server = n.add();
    const auto client = n.add({.accept_incoming = false});
    auto id = n.hosts[client].connect(n.addr(server), n.bus.now());
    madi::REQUIRE!(id.has_value());
    n.run(usec{20'000});
    madi::REQUIRE!(n.hosts[client].connected(*id));
    const auto *sc = n.logs[server].first(record::kind::connected);
    const auto *cc = n.logs[client].first(record::kind::connected);
    madi::REQUIRE!(sc && cc);
    madi::EXPECT!(sc->incoming);
    madi::EXPECT!(!cc->incoming);
    madi::EXPECT!(cc->peer == *id);

    madi::EXPECT_MATCH!(n.hosts[client].send(*id, 1, delivery::reliable_ordered, sunna::priority::normal, text("hello")),
                        {.value});
    madi::EXPECT_MATCH!(n.hosts[server].send(sc->peer, 2, delivery::reliable_unordered, sunna::priority::high, text("welcome")),
                        {.value});
    n.run(usec{20'000});
    const auto *at_server = n.logs[server].first(record::kind::message);
    const auto *at_client = n.logs[client].first(record::kind::message);
    madi::REQUIRE!(at_server && at_client);
    madi::EXPECT!(std::ranges::equal(at_server->bytes, text("hello")));
    madi::EXPECT!(std::ranges::equal(at_client->bytes, text("welcome")));
    madi::EXPECT!(n.hosts[server].stats().accepted == 1u);
    madi::EXPECT!(n.hosts[client].stats().connected == 1u);
    madi::EXPECT!(n.hosts[server].connections() == 1u);
}

[[=madi::Suite{"host", "handshake under loss"}]] void lossy() {
    for (std::uint64_t seed = 1; seed <= 8; ++seed) {
        net n{{.seed = seed, .link = {.loss_ppm = 350'000, .latency = usec{10'000}, .jitter = usec{5'000}}}};
        const auto server = n.add();
        const auto client = n.add({.accept_incoming = false});
        auto id = n.hosts[client].connect(n.addr(server), n.bus.now());
        madi::REQUIRE!(id.has_value());
        n.run(usec{2'900'000});
        madi::EXPECT!(n.hosts[client].connected(*id));
        madi::EXPECT!(n.logs[server].count(record::kind::connected) == 1u); // retries never double-connect
    }
}

[[=madi::Suite{"host", "many clients and broadcast"}]] void many() {
    net n{{.link = {.latency = usec{2'000}}}};
    const auto server = n.add({.max_peers = 8});
    std::vector<sunna::peer_id> ids;
    for (int i = 0; i < 8; ++i) {
        const auto c = n.add({.max_peers = 1, .accept_incoming = false});
        ids.push_back(*n.hosts[c].connect(n.addr(server), n.bus.now()));
    }
    n.run(usec{50'000});
    madi::REQUIRE!(n.hosts[server].connections() == 8u);
    madi::EXPECT!(n.hosts[server].broadcast(0, delivery::reliable_ordered, sunna::priority::normal, text("tick")) == 8u);
    n.run(usec{50'000});
    for (std::size_t c = 1; c <= 8; ++c)
        madi::EXPECT!(n.logs[c].count(record::kind::message) == 1u);
}

[[=madi::Suite{"host", "cookie forgery"}]] void forgery() {
    net n;
    const auto server = n.add();
    attacker eve{*n.bus.attach()}, mallory{*n.bus.attach()};
    const auto to = n.addr(server);

    eve.send(to, sunna::proto::packet_kind::syn, bytes_of(syn_for(7, 0x1234)));
    n.step();
    n.step();
    auto got = eve.drain();
    madi::REQUIRE!(got.size() == 1u);
    madi::REQUIRE!(got[0].first == sunna::proto::packet_kind::cookie);
    auto c = sunna::decode<sunna::proto::cookie_body>(got[0].second);
    madi::REQUIRE!(c.has_value());
    const sunna::proto::accept_body good{sunna::proto::magic, sunna::protocol_fingerprint, 0x1234, c->cookie, 7, c->server_tag,
                                         c->bucket, sunna::proto::version, {}};
    auto attempt = [&](attacker &who, sunna::proto::accept_body a) {
        who.send(to, sunna::proto::packet_kind::accept, bytes_of(a));
        n.step();
        n.step();
    };
    auto altered = good;
    altered.cookie ^= 1; // guessed cookie
    attempt(eve, altered);
    altered = good;
    altered.client_tag = 8; // tags are bound
    attempt(eve, altered);
    altered = good;
    altered.client_salt ^= 1; // salt is bound
    attempt(eve, altered);
    altered = good;
    altered.bucket -= 1; // the bucket is bound (and this one would still be fresh)
    attempt(eve, altered);
    attempt(mallory, good); // a valid cookie replayed from another address
    madi::EXPECT!(n.hosts[server].stats().cookies_rejected == 5u);
    madi::EXPECT!(n.hosts[server].connections() == 0u);

    attempt(eve, good); // the untouched accept: positive control
    madi::EXPECT!(n.hosts[server].connections() == 1u);
    attempt(eve, good); // a duplicate accept is confirmed again, not a second connection
    madi::EXPECT!(n.hosts[server].connections() == 1u);

    eve.send(to, sunna::proto::packet_kind::syn, bytes_of(syn_for(9, 0x77)));
    n.step();
    n.step();
    got = eve.drain();
    auto late = std::ranges::find(got, sunna::proto::packet_kind::cookie, &decltype(got)::value_type::first);
    madi::REQUIRE!(late != got.end());
    c = sunna::decode<sunna::proto::cookie_body>(late->second);
    n.run(usec{8'100'000});
    attempt(eve, {sunna::proto::magic, sunna::protocol_fingerprint, 0x77, c->cookie, 9, c->server_tag, c->bucket,
                  sunna::proto::version, {}});
    madi::EXPECT!(n.hosts[server].stats().cookies_rejected == 6u);
}

[[=madi::Suite{"host", "no amplification"}]] void amplification() {
    net n;
    const auto server = n.add();
    attacker eve{*n.bus.attach()};
    const auto syn = syn_for(5, 1);
    eve.send(n.addr(server), sunna::proto::packet_kind::syn, bytes_of(syn).first(32));
    n.step();
    n.step();
    madi::EXPECT!(eve.drain().empty());
    madi::EXPECT!(n.hosts[server].stats().malformed == 1u);
    madi::EXPECT!(sizeof(sunna::proto::cookie_body) < sizeof(sunna::proto::syn_body));
    madi::EXPECT!(sizeof(sunna::proto::refuse_body) < sizeof(sunna::proto::syn_body));
}

[[=madi::Suite{"host", "v4 protocol refused before cookie"}]] void old_digest() {
    net n;
    const auto server = n.add();
    attacker old{*n.bus.attach()};
    auto syn = syn_for(5, 1);
    syn.version = 4;
    old.send(n.addr(server), sunna::proto::packet_kind::syn, bytes_of(syn));
    n.step();
    n.step();
    const auto got = old.drain();
    madi::REQUIRE!(got.size() == 1u);
    madi::REQUIRE!(got.front().first == sunna::proto::packet_kind::refuse);
    auto reason = sunna::decode<sunna::proto::refuse_body>(got.front().second);
    madi::REQUIRE!(reason.has_value());
    madi::EXPECT!(reason->reason == sunna::proto::refuse_reason::protocol_mismatch);
}

[[=madi::Suite{"host","shared pool exhaustion, reserved control and disconnect reclamation"}]]
void exhaust() {
    net n;
    auto server=n.add({.max_peers=2});
    auto client=n.add({.max_peers=2,.pool=sunna::transport_pool_config{
        .tx_frames=3,.rx_frames=2,.reassembly_blocks=1,.unreliable_bytes=16384,
        .reserved_control_frames=1,.per_peer_frame_limit=2}});
    auto& h=n.hosts[client];
    for(unsigned pass=0;pass<4;++pass) {
        auto a=h.connect(n.addr(server),n.bus.now()),b=h.connect(n.addr(server),n.bus.now());
        n.run(usec{15000});
        madi::REQUIRE!(a && b && h.connected(*a) && h.connected(*b));
        std::array<std::byte,1400> data{};
        madi::REQUIRE!(h.send(*a,0,delivery::reliable_ordered,sunna::priority::normal,data).has_value());
        auto used=h.memory().active_payload_bytes;
        madi::EXPECT!(!h.send(*b,0,delivery::reliable_ordered,sunna::priority::normal,data));
        madi::EXPECT!(used==h.memory().active_payload_bytes);
        madi::REQUIRE!(h.send(*b,0,delivery::reliable_ordered,sunna::priority::control,text("control")).has_value());
        madi::REQUIRE!(h.send(*a,0,delivery::unreliable,sunna::priority::normal,data).has_value());
        madi::EXPECT!(!h.send(*b,0,delivery::unreliable,sunna::priority::normal,data));
        madi::REQUIRE!(h.disconnect(*a) && h.disconnect(*b));
        n.run(usec{10000});
        madi::EXPECT!(!h.memory().active_payload_bytes && !h.memory().active_peers);
    }
    madi::EXPECT!(h.memory().allocation_failures>=8);
}
[[=madi::Suite{"host", "equal storage with different array extents fails the handshake"}]]
void extent_mismatch() {
    using empty = std::array<std::uint8_t, 0>;
    using one = std::array<std::uint8_t, 1>;
    static_assert(sizeof(empty) == sizeof(one));
    net n;
    const auto server = n.add({.fingerprint = sunna::fingerprint_of<empty>});
    const auto client = n.add({.accept_incoming = false, .fingerprint = sunna::fingerprint_of<one>});
    auto pending = n.hosts[client].connect(n.addr(server), n.bus.now());
    madi::REQUIRE!(pending);
    n.run(usec{20'000});
    const auto *failed = n.logs[client].first(record::kind::failed);
    madi::REQUIRE!(failed != nullptr);
    madi::EXPECT!(failed->peer == *pending && failed->why == sunna::error::protocol_mismatch);
}

[[=madi::Suite{"host", "refusals"}]] void refusals() {
    net n;
    const auto server = n.add({.max_peers = 4096, .engine_budget = 1});
    const auto mismatched = n.add({.accept_incoming = false, .fingerprint = 0xBAD});
    const auto first = n.add({.accept_incoming = false});
    const auto second = n.add({.accept_incoming = false});
    auto bad = n.hosts[mismatched].connect(n.addr(server), n.bus.now());
    auto one = n.hosts[first].connect(n.addr(server), n.bus.now());
    n.run(usec{20'000});
    auto two = n.hosts[second].connect(n.addr(server), n.bus.now());
    n.run(usec{20'000});
    madi::REQUIRE!(bad && one && two);
    const auto *f = n.logs[mismatched].first(record::kind::failed);
    madi::REQUIRE!(f != nullptr);
    madi::EXPECT!(f->why == sunna::error::protocol_mismatch);
    madi::EXPECT!(f->peer == *bad);
    madi::EXPECT!(n.hosts[first].connected(*one));
    const auto *full = n.logs[second].first(record::kind::failed);
    madi::REQUIRE!(full != nullptr);
    madi::EXPECT!(full->why == sunna::error::server_full);
    madi::EXPECT_MATCH!(n.hosts[second].send(*two, 0, delivery::unreliable, sunna::priority::normal, text("x")),
                        {.error: sunna::error::unknown_peer});
}

[[=madi::Suite{"host", "handshake timeout"}]] void no_server() {
    net n;
    const auto client = n.add({.accept_incoming = false, .handshake_timeout = usec{1'000'000}});
    auto silent = n.bus.attach(); // nobody services this node
    madi::REQUIRE!(silent.has_value());
    auto id = n.hosts[client].connect(silent->local_address(), n.bus.now());
    madi::REQUIRE!(id.has_value());
    n.run(usec{999'000});
    madi::EXPECT!(n.logs[client].count(record::kind::failed) == 0u);
    n.run(usec{5'000});
    const auto *f = n.logs[client].first(record::kind::failed);
    madi::REQUIRE!(f != nullptr);
    madi::EXPECT!(f->why == sunna::error::handshake_timeout);
    madi::EXPECT!(n.bus.stats().sent >= 4u && n.bus.stats().sent <= 5u);
}

[[=madi::Suite{"host", "disconnect and stale handles"}]] void lifecycle() {
    net n;
    const auto server = n.add();
    const auto client = n.add({.max_peers = 1, .accept_incoming = false});
    auto id = n.hosts[client].connect(n.addr(server), n.bus.now());
    n.run(usec{20'000});
    madi::REQUIRE!(n.hosts[client].connected(*id));
    madi::EXPECT_MATCH!(n.hosts[client].disconnect(*id, 42), {.value});
    n.run(usec{20'000});
    const auto *mine = n.logs[client].first(record::kind::disconnected);
    const auto *theirs = n.logs[server].first(record::kind::disconnected);
    madi::REQUIRE!(mine && theirs);
    madi::EXPECT!(mine->cause == sunna::disconnect_cause::local);
    madi::EXPECT!(theirs->cause == sunna::disconnect_cause::remote);
    madi::EXPECT!(mine->reason == 42u && theirs->reason == 42u);
    madi::EXPECT!(n.hosts[server].connections() == 0u);

    auto again = n.hosts[client].connect(n.addr(server), n.bus.now());
    madi::REQUIRE!(again.has_value());
    madi::EXPECT!(again->slot == id->slot);
    madi::EXPECT!(again->generation != id->generation);
    n.run(usec{20'000});
    madi::EXPECT!(n.hosts[client].connected(*again));
    madi::EXPECT!(!n.hosts[client].connected(*id));
    madi::EXPECT_MATCH!(n.hosts[client].send(*id, 0, delivery::unreliable, sunna::priority::normal, text("x")),
                        {.error: sunna::error::unknown_peer});
    madi::EXPECT_MATCH!(n.hosts[client].disconnect(*id), {.error: sunna::error::unknown_peer});
    madi::EXPECT_MATCH!(n.hosts[client].connect(n.addr(server), n.bus.now()), {.error: sunna::error::capacity_exhausted});
}

[[=madi::Suite{"host", "timeout and stray datagrams"}]] void timeouts() {
    net n;
    const sunna::peer_config pc{.keepalive = usec{50'000}, .timeout = usec{500'000}};
    const auto server = n.add({.peer = pc});
    const auto client = n.add({.peer = pc, .accept_incoming = false});
    auto id = n.hosts[client].connect(n.addr(server), n.bus.now());
    n.run(usec{20'000});
    madi::REQUIRE!(n.hosts[client].connected(*id));

    attacker eve{*n.bus.attach()};
    eve.send(n.addr(server), sunna::proto::packet_kind::data, text("junk-junk")); // tag 0: nobody's
    n.run(usec{5'000});
    madi::EXPECT!(n.hosts[server].stats().unknown_tag == 1u);

    madi::REQUIRE_MATCH!(n.bus.partition(0, 1, n.bus.now(), n.bus.now() + usec{10'000'000}), {.value});
    n.run(usec{700'000});
    const auto *c = n.logs[client].first(record::kind::disconnected);
    const auto *s = n.logs[server].first(record::kind::disconnected);
    madi::REQUIRE!(c && s);
    madi::EXPECT!(c->cause == sunna::disconnect_cause::timed_out);
    madi::EXPECT!(s->cause == sunna::disconnect_cause::timed_out);
}

[[=madi::Suite{"host", "config"}]] void config() {
    sunna::memory_bus bus;
    auto e = *bus.attach();
    madi::EXPECT_MATCH!(host_t::open(e, {.max_peers = 0}), {.error: sunna::error::invalid_argument});
    madi::EXPECT_MATCH!(host_t::open(e, {.peer = {.max_in_flight = 3}}), {.error: sunna::error::invalid_argument});
}

// Handshakes included: connecting, accepting, exchanging and closing never touch the heap.
[[=madi::Suite{"host", "no allocation after open"}]] void zero_alloc() {
    net n{{.link = {.latency = usec{2'000}}}};
    n.hosts.reserve(2);
    n.logs.reserve(2);
    const auto server = n.add();
    const auto client = n.add({.accept_incoming = false});
    auto warm = n.hosts[client].connect(n.addr(server), n.bus.now());
    n.run(usec{20'000});
    (void)n.hosts[client].disconnect(*warm);
    n.run(usec{20'000});
    std::array<std::byte, 64> input{};
    std::uint64_t seen = 0;
    auto count_only = [&](const sunna::host_event &e) noexcept { seen += std::holds_alternative<sunna::message_event>(e); };
    auto c = madi::bench::count([&] {
        auto id = n.hosts[client].connect(n.addr(server), n.bus.now());
        for (int tick = 0; tick < 60; ++tick) {
            for (int ms = 0; ms < 16; ++ms) {
                n.hosts[server].service(n.bus.now(), count_only);
                n.hosts[client].service(n.bus.now(), count_only);
                (void)n.hosts[server].flush(n.bus.now());
                (void)n.hosts[client].flush(n.bus.now());
                n.bus.advance(usec{1'000});
            }
            if (id)
                (void)n.hosts[client].send(*id, 1, delivery::reliable_ordered, sunna::priority::high, input);
            (void)n.hosts[server].broadcast(2, delivery::sequenced, sunna::priority::normal, input);
        }
        if (id)
            (void)n.hosts[client].disconnect(*id);
    });
    madi::REQUIRE!(c.has_value());
    madi::EXPECT!(c->allocations_tracked);
    madi::EXPECT!(c->allocations == 0u);
    madi::EXPECT!(seen > 100u);
}


[[=madi::Suite{"host", "sealed connect and exchange under loss"}]] void sealed_exchange() {
    for (std::uint64_t seed = 1; seed <= 8; ++seed) {
        sealed_net n{{.seed = seed, .link = {.loss_ppm = 350'000, .latency = usec{10'000}, .jitter = usec{5'000}}}};
        const auto server = n.add();
        const auto client = n.add({.accept_incoming = false, .server_key = n.hosts[0].identity()});
        auto id = n.hosts[client].connect(n.addr(server), n.bus.now());
        madi::REQUIRE!(id.has_value());
        n.run(usec{2'900'000});
        madi::REQUIRE!(n.hosts[client].connected(*id));
        madi::EXPECT!(n.logs[server].count(record::kind::connected) == 1u);
        const auto *sc = n.logs[server].first(record::kind::connected);
        madi::REQUIRE!(sc != nullptr);
        madi::EXPECT_MATCH!(n.hosts[client].send(*id, 1, delivery::reliable_ordered, sunna::priority::normal, text("sealed hello")),
                            {.value});
        madi::EXPECT_MATCH!(n.hosts[server].send(sc->peer, 1, delivery::reliable_ordered, sunna::priority::normal, text("sealed reply")),
                            {.value});
        n.run(usec{2'000'000});
        const auto *at_server = n.logs[server].first(record::kind::message);
        const auto *at_client = n.logs[client].first(record::kind::message);
        madi::REQUIRE!(at_server && at_client);
        madi::EXPECT!(std::ranges::equal(at_server->bytes, text("sealed hello")));
        madi::EXPECT!(std::ranges::equal(at_client->bytes, text("sealed reply")));
    }
}

[[=madi::Suite{"host", "sealed pinning"}]] void sealed_pinning() {
    sealed_net n;
    const auto server = n.add();
    const auto impostor = n.add();
    const auto client = n.add({.accept_incoming = false, .server_key = n.hosts[server].identity()});
    madi::EXPECT!(n.hosts[server].identity() != n.hosts[impostor].identity());
    auto bad = n.hosts[client].connect(n.addr(impostor), n.bus.now());
    auto good = n.hosts[client].connect(n.addr(server), n.bus.now());
    madi::REQUIRE!(bad.has_value() && good.has_value());
    n.run(usec{50'000});
    madi::EXPECT!(n.hosts[client].connected(*good));
    madi::EXPECT!(!n.hosts[client].connected(*bad));
    const auto *f = n.logs[client].first(record::kind::failed);
    madi::REQUIRE!(f != nullptr);
    madi::EXPECT!(f->peer == *bad);
    madi::EXPECT!(f->why == sunna::error::untrusted_server);
    madi::EXPECT!(n.hosts[impostor].connections() == 0u); // the client never sent its accept
}

[[=madi::Suite{"host", "sealed identity survives save and load"}]] void sealed_identity() {
    auto key = sunna::ecdh_key::generate();
    madi::REQUIRE!(key.has_value());
    auto saved = key->save();
    madi::REQUIRE!(saved.has_value());
    sealed_net n;
    const auto server = n.add({.identity = *saved});
    madi::EXPECT!(n.hosts[server].identity() == key->public_bytes());
    const auto client = n.add({.accept_incoming = false, .server_key = key->public_bytes()});
    auto id = n.hosts[client].connect(n.addr(server), n.bus.now());
    madi::REQUIRE!(id.has_value());
    n.run(usec{20'000});
    madi::EXPECT!(n.hosts[client].connected(*id));
    sunna::memory_bus bus;
    auto e = bus.attach();
    madi::REQUIRE!(e.has_value());
    madi::EXPECT_MATCH!(host_t::open(*e, {.identity = *saved}), {.error: sunna::error::invalid_argument});
}

[[=madi::Suite{"host", "security mode mismatch refused"}]] void sealed_mismatch() {
    sunna::memory_bus bus;
    auto plain = make<host_t>(bus);
    auto sealed = make<sealed_t>(bus, {.accept_incoming = false});
    auto plain_client = make<host_t>(bus, {.accept_incoming = false});
    auto sealed_server = make<sealed_t>(bus);
    log lp, ls, lpc, lss;
    auto a = sealed.connect(plain.endpoint().local_address(), bus.now());
    auto b = plain_client.connect(sealed_server.endpoint().local_address(), bus.now());
    madi::REQUIRE!(a.has_value() && b.has_value());
    for (int i = 0; i < 50; ++i) {
        plain.service(bus.now(), lp);
        sealed.service(bus.now(), ls);
        plain_client.service(bus.now(), lpc);
        sealed_server.service(bus.now(), lss);
        (void)plain.flush(bus.now());
        (void)sealed.flush(bus.now());
        (void)plain_client.flush(bus.now());
        (void)sealed_server.flush(bus.now());
        bus.advance(usec{1'000});
    }
    for (const log *l : {&ls, &lpc}) {
        const auto *f = l->first(record::kind::failed);
        madi::REQUIRE!(f != nullptr);
        madi::EXPECT!(f->why == sunna::error::protocol_mismatch);
    }
    madi::EXPECT!(plain.connections() == 0u);
    madi::EXPECT!(sealed_server.connections() == 0u);
}

[[=madi::Suite{"host", "sealed steady state does not allocate"}]] void sealed_zero_alloc() {
    sealed_net n;
    const auto server = n.add();
    const auto client = n.add({.accept_incoming = false});
    auto id = n.hosts[client].connect(n.addr(server), n.bus.now());
    madi::REQUIRE!(id.has_value());
    n.run(usec{20'000});
    madi::REQUIRE!(n.hosts[client].connected(*id));
    std::array<std::byte, 200> m{};
    std::size_t received = 0;
    auto count = [&](const sunna::host_event &e) noexcept { received += std::holds_alternative<sunna::message_event>(e); };
    const auto measured = madi::bench::count([&] {
        for (int tick = 0; tick < 60; ++tick) {
            (void)n.hosts[client].send(*id, 0, delivery::reliable_ordered, sunna::priority::normal, m);
            n.hosts[client].service(n.bus.now(), count);
            n.hosts[server].service(n.bus.now(), count);
            (void)n.hosts[client].flush(n.bus.now());
            (void)n.hosts[server].flush(n.bus.now());
            n.bus.advance(usec{16'667});
        }
    });
    madi::REQUIRE!(measured.has_value());
    madi::EXPECT!(measured->allocations_tracked);
    madi::EXPECT!(measured->allocations == 0u);
    madi::EXPECT!(received >= 55u);
}

[[=madi::Suite{"host", "effects"}]] void effects() {
    // Whole hosts over the MemoryBus endpoint, plaintext and sealed: service() includes the
    // simulator's receive path, the handshake and, when sealed, GCM and key agreement.
    sunna::memory_bus bus;
    auto host = make(bus);
    auto sealed = make<sealed_t>(bus);
    std::array<std::byte, 8> m{};
    auto ignore = [](const sunna::host_event &) noexcept {};
    constexpr auto forbid = madi::forbid{madi::allocate, madi::deallocate, madi::io, madi::blocking, madi::throws};
    madi::EXPECT_EFFECTS!(host.service(sunna::usec{0}, ignore), forbid);
    madi::EXPECT_EFFECTS!(host.flush(sunna::usec{0}), forbid);
    madi::EXPECT_EFFECTS!(host.connect(sunna::address::bus_node(1), sunna::usec{0}), forbid);
    madi::EXPECT_EFFECTS!(host.send(sunna::peer_id{}, 0, delivery::reliable_ordered, sunna::priority::normal, m), forbid);
    madi::EXPECT_EFFECTS!(sealed.flush(sunna::usec{0}), forbid);
    madi::EXPECT_EFFECTS!(sealed.send(sunna::peer_id{}, 0, delivery::reliable_ordered, sunna::priority::normal, m), forbid);
    constexpr auto sealed_forbid = madi::forbid{madi::io, madi::blocking, madi::throws};
    madi::EXPECT_EFFECTS!(sealed.service(sunna::usec{0}, ignore), sealed_forbid);
}
}
