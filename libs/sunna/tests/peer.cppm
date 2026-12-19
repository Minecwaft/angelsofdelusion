export module sunna_tests.peer;
import sunna_fixture.capture;
import std;
import madi;
import madi.bench;
import sunna;

namespace sunna_tests::peer {
using sunna::usec;
using sunna::proto::delivery;

struct message {
    std::uint8_t channel;
    delivery d;
    std::span<const std::byte> bytes;
};

struct link {
    sunna::memory_bus bus;
    sunna::bus_endpoint ea, eb;
    sunna::peer a, b;
    capture<message> at_a, at_b;

    link(const sunna::bus_config &bc, const sunna::peer_config &pc)
        : bus(bc), ea(*bus.attach()), eb(*bus.attach()), a(*sunna::peer::create(pc)), b(*sunna::peer::create(pc)) {
        a.open(eb.local_address(), 2, bus.now());
        b.open(ea.local_address(), 1, bus.now());
    }

    template <class Store> void pump(sunna::bus_endpoint &e, sunna::peer &p, Store &&store) {
        e.receive([&](const sunna::datagram_view &v) noexcept {
            auto h = sunna::decode<sunna::proto::datagram_header>(v.bytes);
            if (!h)
                return;
            const std::span<const std::byte> body(v.bytes.data() + sizeof *h, v.bytes.size() - sizeof *h);
            if (!sunna::checksum_ok(*h, body))
                return;
            p.receive(*h, body, bus.now(), store);
        }, 1u << 16);
    }

    void step(usec dt = usec{1'000}) {
        (void)a.flush(ea, bus.now());
        (void)b.flush(eb, bus.now());
        bus.advance(dt);
        pump(ea, a, [&](std::uint8_t c, delivery d, std::span<const std::byte> m) noexcept {
            at_a.push_back({c, d, m});
        });
        pump(eb, b, [&](std::uint8_t c, delivery d, std::span<const std::byte> m) noexcept {
            at_b.push_back({c, d, m});
        });
        madi::REQUIRE!(!at_a.overflow() && !at_b.overflow());
    }
};

std::vector<std::byte> numbered(std::uint32_t n, std::size_t size) {
    std::vector<std::byte> v(size);
    for (std::size_t i = 0; i < size; ++i)
        v[i] = static_cast<std::byte>((n * 31u + i) & 0xFF);
    std::memcpy(v.data(), &n, std::min<std::size_t>(4, size));
    return v;
}
std::uint32_t number_of(const message &m) {
    std::uint32_t n = 0;
    std::memcpy(&n, m.bytes.data(), std::min<std::size_t>(4, m.bytes.size()));
    return n;
}

// Keeps calling send until it is accepted, stepping the link on backpressure.
void send_all(link &l, std::uint8_t ch, delivery d, std::span<const std::byte> m, sunna::priority p = sunna::priority::normal) {
    for (int tries = 0; tries < 100'000; ++tries) {
        auto r = l.a.send(ch, d, p, m);
        if (r)
            return;
        madi::REQUIRE_MATCH!(r, {.error: sunna::error::backpressure});
        l.step();
    }
    madi::EXPECT!(false);
}

const sunna::bus_config hostile{.seed = 99,
                                .link = {.loss_ppm = 120'000, .latency = usec{2'000}, .jitter = usec{2'000},
                                         .reorder_ppm = 200'000, .duplicate_ppm = 100'000}};
}

export namespace sunna_tests::peer {
[[=madi::Suite{"peer", "delivery classes under loss, reorder and duplication"}]] void classes() {
    link l{hostile, {}};
    std::uint32_t ordered = 0, unordered = 0, sequenced = 0;
    for (int tick = 0; tick < 600; ++tick) {
        send_all(l, 1, delivery::reliable_ordered, numbered(ordered++, 48));
        if (tick % 3 == 0)
            send_all(l, 2, delivery::reliable_unordered, numbered(unordered++, 32));
        if (tick % 2 == 0)
            send_all(l, 3, delivery::sequenced, numbered(sequenced++, 24));
        l.step();
    }
    for (int i = 0; i < 3'000 && l.a.stats().frames_in_flight != 0; ++i)
        l.step();

    std::vector<std::uint32_t> o, u, s;
    for (const auto &m : l.at_b) {
        (m.d == delivery::reliable_ordered ? o : m.d == delivery::reliable_unordered ? u : s).push_back(number_of(m));
        madi::EXPECT!(std::ranges::equal(m.bytes, numbered(number_of(m), m.bytes.size())));
    }
    madi::EXPECT!(o.size() == ordered);
    madi::EXPECT!(std::ranges::equal(o, std::views::iota(0u, ordered)));
    std::ranges::sort(u);
    madi::EXPECT!(std::ranges::equal(u, std::views::iota(0u, unordered)));
    madi::EXPECT!(std::ranges::is_sorted(s));
    madi::EXPECT!(std::ranges::adjacent_find(s) == s.end());
    const auto st = l.a.stats();
    madi::EXPECT!(st.retransmits > 0u);
    madi::EXPECT!(st.losses > 0u);
    madi::EXPECT!(st.frames_in_flight == 0u);
    madi::EXPECT!(l.b.stats().duplicates > 0u);
}

[[=madi::Suite{"peer", "fragmented messages"}]] void fragments() {
    link l{{.seed = 5, .link = {.loss_ppm = 150'000, .latency = usec{1'500}, .jitter = usec{1'000}}}, {}};
    std::vector<std::vector<std::byte>> sent;
    for (std::uint32_t i = 0; i < 6; ++i) {
        sent.push_back(numbered(i, 32 * 1024 + i * 100));
        send_all(l, 4, delivery::reliable_ordered, sent.back(), sunna::priority::bulk);
        // Small ordered messages behind each snapshot must wait for it.
        send_all(l, 4, delivery::reliable_ordered, numbered(1000 + i, 16));
        send_all(l, 5, delivery::reliable_unordered, numbered(2000 + i, 9'000));
    }
    for (int i = 0; i < 5'000 && l.a.stats().frames_in_flight != 0; ++i)
        l.step();
    std::vector<std::uint32_t> on4;
    std::size_t on5 = 0;
    for (const auto &m : l.at_b) {
        if (m.channel == 4) {
            on4.push_back(number_of(m));
            if (m.bytes.size() > 16)
                madi::EXPECT!(std::ranges::equal(m.bytes, sent[number_of(m)]));
        } else if (m.channel == 5) {
            ++on5;
            madi::EXPECT!(std::ranges::equal(m.bytes, numbered(number_of(m), 9'000)));
        }
    }
    const std::vector<std::uint32_t> want{0, 1000, 1, 1001, 2, 1002, 3, 1003, 4, 1004, 5, 1005};
    madi::EXPECT!(on4 == want);
    madi::EXPECT!(on5 == 6u);
}

[[=madi::Suite{"peer", "coalescing"}]] void coalescing() {
    link l{{}, {}};
    for (std::uint32_t i = 0; i < 100; ++i)
        madi::REQUIRE_MATCH!(l.a.send(1, delivery::reliable_ordered, sunna::priority::normal, numbered(i, 16)), {.value});
    (void)l.a.flush(l.ea, l.bus.now());
    madi::EXPECT!(l.a.stats().datagrams_sent == 4u);
}

[[=madi::Suite{"peer", "ordered window never stalls"}]] void no_stall() {
    sunna::peer_config pc{.max_in_flight = 16};
    link l{{.seed = 3, .link = {.loss_ppm = 200'000, .latency = usec{1'000}, .jitter = usec{3'000}, .reorder_ppm = 300'000}}, pc};
    madi::REQUIRE_MATCH!(l.bus.partition(0, 1, usec{20'000}, usec{120'000}), {.value});
    for (std::uint32_t i = 0; i < 2'000; ++i)
        send_all(l, 0, delivery::reliable_ordered, numbered(i, 40));
    for (int i = 0; i < 20'000 && l.a.stats().frames_in_flight != 0; ++i)
        l.step();
    madi::REQUIRE!(l.at_b.size() == 2'000u);
    for (std::uint32_t i = 0; i < 2'000; ++i)
        madi::EXPECT!(number_of(l.at_b[i]) == i);
    madi::EXPECT!(l.a.state() == sunna::peer_state::connected);
}

[[=madi::Suite{"peer", "rto backs off per event"}]] void rto() {
    link l{{.link = {.latency = usec{5'000}}}, {}};
    for (int i = 0; i < 50; ++i) {
        (void)l.a.send(0, delivery::reliable_ordered, sunna::priority::normal, numbered(static_cast<std::uint32_t>(i), 8));
        l.step();
    }
    const auto before = l.a.stats();
    madi::REQUIRE!(before.timeouts == 0u);
    madi::REQUIRE_MATCH!(l.bus.partition(0, 1, l.bus.now(), l.bus.now() + usec{400'000}), {.value});
    for (int i = 0; i < 32; ++i)
        (void)l.a.send(0, delivery::reliable_ordered, sunna::priority::normal, numbered(100, 8));
    l.step();
    for (int i = 0; i < 400 && l.a.stats().timeouts == 0; ++i)
        l.step();
    const auto first = l.a.stats();
    madi::EXPECT!(first.timeouts == 1u);
    madi::EXPECT!(first.rto == 2 * before.rto); // one doubling, although many datagrams expired
    for (int i = 0; i < 2'000 && l.a.stats().frames_in_flight != 0; ++i)
        l.step();
    madi::EXPECT!(l.a.stats().frames_in_flight == 0u);
    madi::EXPECT!(l.a.stats().rto < first.rto); // restored by fresh samples
}

[[=madi::Suite{"peer", "staggered datagrams keep their timeout within a flight"}]] void staggered_rto() {
    link l{{.link = {.latency = usec{500'000}}}, {.pacing = false}};
    send_all(l, 0, delivery::reliable_ordered, numbered(1, 8));
    l.step(usec{20'000});
    send_all(l, 0, delivery::reliable_ordered, numbered(2, 8));
    l.step(usec{80'000});
    // Sent at 0 and 20 ms. Only the first is due at 100 ms.
    l.step(usec{19'999});
    madi::EXPECT!(l.a.stats().retransmits == 1u && l.a.stats().timeouts == 1u);
    l.step(usec{1});
    madi::EXPECT!(l.a.stats().retransmits == 1u);
    l.step(usec{179'999});
    madi::EXPECT!(l.a.stats().retransmits == 2u && l.a.stats().timeouts == 1u);
    madi::EXPECT!(l.a.stats().rto == usec{200'000});
    l.step(usec{1});
    madi::EXPECT!(l.a.stats().retransmits == 2u);
    l.step(usec{20'000});
    madi::EXPECT!(l.a.stats().retransmits == 3u && l.a.stats().timeouts == 2u);
    l.step();
    madi::EXPECT!(l.a.stats().retransmits == 4u && l.a.stats().timeouts == 2u);
    madi::EXPECT!(l.a.stats().rto == usec{400'000});
}

[[=madi::Suite{"peer", "timeout and disconnect"}]] void lifecycle() {
    link l{{}, {.keepalive = usec{50'000}, .timeout = usec{500'000}}};
    for (int i = 0; i < 2'000; ++i) // two idle seconds: keepalives hold the connection
        l.step();
    madi::EXPECT!(l.a.state() == sunna::peer_state::connected);
    madi::REQUIRE_MATCH!(l.bus.partition(0, 1, l.bus.now(), l.bus.now() + usec{10'000'000}), {.value});
    for (int i = 0; i < 600; ++i)
        l.step();
    madi::EXPECT!(l.a.state() == sunna::peer_state::timed_out);

    link m{{}, {}};
    m.a.disconnect(77);
    m.step();
    m.step();
    madi::EXPECT!(m.a.state() == sunna::peer_state::closed);
    madi::EXPECT!(m.b.remote_closed());
    madi::EXPECT_MATCH!(m.a.send(0, delivery::unreliable, sunna::priority::normal, numbered(1, 4)),
                        {.error: sunna::error::not_connected});
}

[[=madi::Suite{"peer", "send errors"}]] void send_errors() {
    link l{{}, {.max_in_flight = 8, .max_message_bytes = 4'096}};
    auto small = numbered(1, 8);
    madi::EXPECT_MATCH!(l.a.send(16, delivery::unreliable, sunna::priority::normal, small),
                        {.error: sunna::error::invalid_argument});
    madi::EXPECT_MATCH!(l.a.send(0, delivery::unreliable, sunna::priority::normal, numbered(1, 4'097)),
                        {.error: sunna::error::message_too_large});
    for (int i = 0; i < 8; ++i)
        madi::EXPECT_MATCH!(l.a.send(0, delivery::reliable_unordered, sunna::priority::normal, small), {.value});
    madi::EXPECT_MATCH!(l.a.send(0, delivery::reliable_unordered, sunna::priority::normal, small),
                        {.error: sunna::error::backpressure});
    madi::EXPECT!(l.a.stats().messages_sent==8);
    link f{{}, {.max_in_flight=8,.max_message_bytes=4096,.reassembly_slots=1,.unreliable_queue_bytes=2048}};
    auto send = [&](delivery d,unsigned bytes,bool snapshot=false) {
        return f.a.send(0,d,sunna::priority::normal,numbered(1,bytes),snapshot);
    };
    madi::REQUIRE!(send(delivery::reliable_ordered,3000).has_value());
    madi::EXPECT_MATCH!(send(delivery::reliable_unordered,3000), {.error:sunna::error::backpressure});
    madi::EXPECT_MATCH!(send(delivery::unreliable,3000), {.error:sunna::error::backpressure});
    madi::EXPECT!(f.a.stats().messages_sent==1);
    for(unsigned i=0;i<4;++i) madi::REQUIRE!(send(delivery::reliable_unordered,8).has_value());
    madi::EXPECT_MATCH!(send(delivery::reliable_unordered,3000), {.error:sunna::error::backpressure});
    madi::REQUIRE!(send(delivery::unreliable,1500,true).has_value());
    madi::REQUIRE!(send(delivery::unreliable,1500,true).has_value());
    madi::EXPECT!(f.a.stats().messages_sent==7 && f.a.stats().superseded_snapshots==1);
    madi::EXPECT_MATCH!(sunna::validate({.max_in_flight = 100}), {.error: sunna::error::invalid_argument});
}

[[=madi::Suite{"peer", "no allocation in steady state"}]] void zero_alloc() {
    sunna::memory_bus bus{{.seed = 2, .link = {.loss_ppm = 50'000, .latency = usec{3'000}}}};
    auto ea = *bus.attach(), eb = *bus.attach();
    sunna::peer a=*sunna::peer::create(), b=*sunna::peer::create();
    a.open(eb.local_address(), 2, bus.now());
    b.open(ea.local_address(), 1, bus.now());
    std::uint64_t delivered = 0;
    auto count = [&](std::uint8_t, delivery, std::span<const std::byte>) noexcept { ++delivered; };
    auto pump = [&](sunna::bus_endpoint &e, sunna::peer &p) {
        e.receive([&](const sunna::datagram_view &v) noexcept {
            auto h = sunna::decode<sunna::proto::datagram_header>(v.bytes);
            if (h)
                p.receive(*h, std::span<const std::byte>(v.bytes.data() + sizeof *h, v.bytes.size() - sizeof *h),
                          bus.now(), count);
        }, 1u << 16);
    };
    std::array<std::byte, 64> input{};
    std::array<std::byte, 3'000> snapshot{};
    auto tick = [&] {
        (void)a.send(1, delivery::reliable_ordered, sunna::priority::high, input);
        (void)a.send(2, delivery::sequenced, sunna::priority::normal, snapshot);
        (void)b.send(1, delivery::reliable_unordered, sunna::priority::normal, input);
        (void)a.flush(ea, bus.now());
        (void)b.flush(eb, bus.now());
        bus.advance(usec{16'667});
        pump(ea, a);
        pump(eb, b);
    };
    for (int i = 0; i < 10; ++i) // warm-up
        tick();
    auto c = madi::bench::count([&] {
        for (int i = 0; i < 60; ++i)
            tick();
    });
    madi::REQUIRE!(c.has_value());
    madi::EXPECT!(c->allocations_tracked);
    madi::EXPECT!(c->allocations == 0u);
    madi::EXPECT!(delivered > 100u);
}

[[=madi::Suite{"peer", "memory budget"}]] void budget() {
    madi::EXPECT!(!sunna::peer::create({.max_in_flight=3}));
    auto c = madi::bench::count([] {
        sunna::peer p=*sunna::peer::create();
        madi::bench::do_not_optimize!(p);
    });
    madi::REQUIRE!(c.has_value());
    madi::EXPECT!(c->allocations_tracked);
    madi::EXPECT!(c->allocated_bytes <= 1'310'720u); // 1.25 MiB
    auto small = madi::bench::count([] {
        auto p=sunna::peer::create({.max_in_flight = 64, .max_datagrams_in_flight = 64, .max_message_bytes = 16 * 1024,
                       .reassembly_slots = 1, .unreliable_queue_bytes = 4 * 1024, .channels = 4});
        madi::bench::do_not_optimize!(p);
    });
    madi::REQUIRE!(small.has_value());
    madi::EXPECT!(small->allocated_bytes <= 256u * 1024u);
}

const sunna::session_keys a_keys{{std::byte{1}}, {std::byte{2}}}, b_keys{{std::byte{2}}, {std::byte{1}}};

[[=madi::Suite{"peer", "sealed delivery under loss"}]] void sealed_delivery() {
    link l{hostile, {}};
    l.a.secure(a_keys);
    l.b.secure(b_keys);
    for (std::uint32_t i = 0; i < 300; ++i)
        send_all(l, 1, delivery::reliable_ordered, numbered(i, 1 + (i * 37) % 3000));
    for (int i = 0; i < 4000 && l.at_b.size() < 300; ++i)
        l.step();
    madi::REQUIRE!(l.at_b.size() == 300u);
    for (std::uint32_t i = 0; i < 300; ++i)
        madi::EXPECT!(std::ranges::equal(l.at_b[i].bytes, numbered(i, 1 + (i * 37) % 3000)));
    // The link duplicates datagrams; the replay window refuses every copy after the first.
    madi::EXPECT!(l.b.stats().rejected > 0u);
    madi::EXPECT!(l.a.secured() && l.b.secured());
}

struct capture {
    using frame = std::inplace_vector<std::byte, sunna::proto::max_datagram>;
    std::vector<frame> storage = std::vector<frame>(513);
    std::span<frame> sent{storage.data(), 0};
    sunna::address local_address() const noexcept { return sunna::address::bus_node(1); }
    sunna::result<void> send(const sunna::address &, std::span<const std::byte> head, std::span<const std::byte> body) noexcept {
        if (sent.size() == storage.size() || head.size() + body.size() > frame::capacity())
            return std::unexpected(sunna::error::backpressure);
        auto &d = storage[sent.size()];
        for (auto b : head) d.unchecked_push_back(b);
        for (auto b : body) d.unchecked_push_back(b);
        sent = {storage.data(), sent.size() + 1};
        return {};
    }
    sunna::result<void> flush() noexcept { return {}; }
    template <sunna::datagram_sink S> std::size_t receive(S &&, std::size_t) noexcept { return 0; }
};
static_assert(sunna::datagram_endpoint<capture>);

[[=madi::Suite{"peer","sealed burst admits reordered packets once through age 511"}]]
void burst() {
    sunna::peer a=*sunna::peer::create(), b=*sunna::peer::create();
    a.open(sunna::address::bus_node(2),2,usec{0});
    b.open(sunna::address::bus_node(1),1,usec{0});
    a.secure(a_keys);
    b.secure(b_keys);
    capture io;
    for(unsigned i=0;i<513;++i) a.send_control_now(io,sunna::proto::packet_kind::ack,usec{i});
    madi::REQUIRE!(io.sent.size()==513);
    auto receive=[&](unsigned i){
        auto raw=std::span<const std::byte>(io.sent[i]);
        auto h=sunna::decode<sunna::proto::datagram_header>(raw);
        return h && b.receive(*h,raw.subspan(sizeof *h),usec{514},[](auto,auto,auto) noexcept {});
    };
    madi::REQUIRE!(receive(512));
    for(unsigned i:{1u,2u,255u,448u,511u}) {
        madi::EXPECT!(receive(i));
        madi::EXPECT!(!receive(i));
    }
    madi::EXPECT!(!receive(0));
}
[[=madi::Suite{"peer", "sealed rejects replay, tampering and downgrade"}]] void sealed_rejects() {
    sunna::peer a=*sunna::peer::create(), b=*sunna::peer::create();
    a.open(sunna::address::bus_node(2), 2, usec{0});
    b.open(sunna::address::bus_node(1), 1, usec{0});
    a.secure(a_keys);
    b.secure(b_keys);
    capture io;
    madi::REQUIRE_MATCH!(a.send(0, delivery::reliable_ordered, sunna::priority::normal, numbered(7, 40)), {.value});
    madi::REQUIRE_MATCH!(a.flush(io, usec{0}), {.value});
    madi::REQUIRE!(io.sent.size() == 1u);
    const auto d = io.sent[0];
    const auto deliver = [&](std::span<const std::byte> raw, std::size_t &got) -> bool {
        auto h = sunna::decode<sunna::proto::datagram_header>(raw);
        if (!h)
            return false;
        const std::span<const std::byte> body(raw.data() + sizeof *h, raw.size() - sizeof *h);
        return b.receive(*h, body, usec{0}, [&](std::uint8_t, delivery, std::span<const std::byte>) noexcept { ++got; });
    };
    std::size_t got = 0;
    auto h = sunna::decode<sunna::proto::datagram_header>(d);
    madi::REQUIRE!(h.has_value());
    madi::EXPECT!((h->flags & sunna::proto::flag_encrypted) != 0);
    madi::EXPECT!((h->flags & sunna::proto::flag_checksum) == 0);
    const auto plain = numbered(7, 40);
    madi::EXPECT!(std::ranges::search(d, plain).empty());

    for (std::size_t at : {std::size_t{3}, sizeof *h + 2, sizeof *h + 12, d.size() - 1}) { // header, number, body, tag
        auto bad = d;
        bad[at] ^= std::byte{0x40};
        madi::EXPECT!(!deliver(bad, got));
    }
    madi::EXPECT!(got == 0u);
    madi::EXPECT!(deliver(d, got));
    madi::EXPECT!(a.stats().bytes_sent==d.size() && b.stats().bytes_received==d.size());
    madi::EXPECT!(got == 1u);
    madi::EXPECT!(!deliver(d, got)); // replay
    madi::EXPECT!(got == 1u);

    // Downgrade: the same message as a plaintext datagram is refused by a sealed peer.
    sunna::peer plain_peer=*sunna::peer::create();
    plain_peer.open(sunna::address::bus_node(2), 2, usec{0});
    capture io2;
    madi::REQUIRE_MATCH!(plain_peer.send(0, delivery::reliable_ordered, sunna::priority::normal, plain), {.value});
    madi::REQUIRE_MATCH!(plain_peer.flush(io2, usec{0}), {.value});
    madi::REQUIRE!(io2.sent.size() == 1u);
    madi::EXPECT!(!deliver(io2.sent[0], got));
    madi::EXPECT!(got == 1u);
    madi::EXPECT!(b.stats().rejected == 6u);

    // A peer with the wrong keys cannot inject.
    sunna::peer mallory=*sunna::peer::create();
    mallory.open(sunna::address::bus_node(2), 2, usec{0});
    mallory.secure({{std::byte{9}}, {std::byte{9}}});
    capture io3;
    madi::REQUIRE_MATCH!(mallory.send(0, delivery::reliable_ordered, sunna::priority::normal, plain), {.value});
    madi::REQUIRE_MATCH!(mallory.flush(io3, usec{0}), {.value});
    madi::EXPECT!(!deliver(io3.sent[0], got));
    madi::EXPECT!(got == 1u);
}

[[=madi::Suite{"peer", "effects"}]] void effects() {
    sunna::memory_bus bus{};
    auto e = *bus.attach();
    sunna::peer p=*sunna::peer::create();
    std::array<std::byte, 16> m{};
    sunna::proto::datagram_header h{};
    constexpr auto forbid = madi::forbid{madi::allocate, madi::deallocate, madi::io, madi::blocking, madi::throws};
    madi::EXPECT_EFFECTS!(p.send(0, delivery::reliable_ordered, sunna::priority::normal, m), forbid);
    madi::EXPECT_EFFECTS!(p.flush(e, bus.now()), forbid);
    madi::EXPECT_EFFECTS!(p.receive(h, m, bus.now(), [](std::uint8_t, delivery, std::span<const std::byte>) noexcept {}),
                          forbid);
    p.secure(a_keys);
    madi::EXPECT_EFFECTS!(p.flush(e, bus.now()), forbid); // sealed paths are in the same functions
}
}

export namespace sunna_tests::peer {
[[=madi::Suite{"peer","superseding a pending snapshot preserves unrelated frames"}]]
void supersession() {
    link l{{}, {.unreliable_queue_bytes=1200}};
    auto old=numbered(1,900),other=numbered(2,50),fresh=numbered(3,950);
    madi::REQUIRE!(l.a.send(1,delivery::sequenced,sunna::priority::high,old,true).has_value());
    madi::REQUIRE!(l.a.send(2,delivery::sequenced,sunna::priority::normal,other).has_value());
    madi::REQUIRE!(l.a.send(1,delivery::sequenced,sunna::priority::high,fresh,true).has_value());
    for(unsigned i=0;i<10;++i) l.step();
    madi::REQUIRE!(l.b.stats().messages_delivered==2 && l.at_b.size()==2);
    madi::EXPECT!(l.a.stats().superseded_snapshots==1 && std::ranges::equal(l.at_b[0].bytes, other) && std::ranges::equal(l.at_b[1].bytes, fresh));
}
}
