export module sunna_tests.reliability;
import std;
import madi;
import sunna;

export namespace sunna_tests::reliability {
using sunna::usec;

[[=madi::Suite{"rtt", "estimator"}, =madi::constant]] constexpr void estimator() {
    sunna::rtt_estimator r;
    madi::EXPECT!(r.rto() == usec{100'000});
    r.sample(usec{20'000});
    madi::EXPECT!(r.srtt() == usec{20'000});
    madi::EXPECT!(r.rto() == usec{60'000});
    for (int i = 0; i < 50; ++i)
        r.sample(usec{20'000});
    madi::EXPECT!(r.srtt() == usec{20'000});
    madi::EXPECT!(r.rto() == usec{30'000}); // the 10 ms variance floor
}

[[=madi::Suite{"rtt", "backoff once per event"}, =madi::constant]] constexpr void backoff() {
    sunna::rtt_estimator r;
    for (int i = 0; i < 20; ++i)
        r.sample(usec{20'000});
    const auto base = r.rto();
    r.on_timeout();
    madi::EXPECT!(r.rto() == 2 * base);
    r.on_timeout();
    madi::EXPECT!(r.rto() == 4 * base);
    r.sample(usec{20'000});
    madi::EXPECT!(r.rto() == base);
    for (int i = 0; i < 20; ++i)
        r.on_timeout();
    madi::EXPECT!(r.rto() == usec{1'000'000}); // clamped
}

[[=madi::Suite{"congestion", "slow start and avoidance"}, =madi::constant]] constexpr void growth() {
    sunna::congestion_window c{{.initial = 12'000, .min = 4'800, .max = 1'000'000}};
    c.on_ack(1'200);
    madi::EXPECT!(c.window() == 13'200u); // slow start: +bytes
    madi::EXPECT!(c.on_loss(5, 10));
    madi::EXPECT!(c.window() == 6'600u);
    // Losses up to the recovery point are the same event.
    madi::EXPECT!(!c.on_loss(7, 12));
    madi::EXPECT!(c.window() == 6'600u);
    c.on_ack(1'200);
    madi::EXPECT!(c.window() == 6'600u + 1'200u * 1'200u / 6'600u); // avoidance: +MSS per window
    madi::EXPECT!(c.on_loss(11, 20));
    c.on_timeout(30);
    madi::EXPECT!(c.window() == 4'800u);
}

[[=madi::Suite{"congestion", "pacer"}, =madi::constant]] constexpr void pacing() {
    sunna::pacer p{2'400};
    madi::EXPECT!(p.ready());
    p.spend(1'200);
    p.spend(1'200);
    madi::EXPECT!(!p.ready());
    p.refill(usec{1'000}, 12'000, usec{10'000});
    madi::EXPECT!(p.ready());
}

[[=madi::Suite{"channel", "send window"}]] void window() {
    sunna::send_window w{8};
    for (int i = 0; i < 8; ++i)
        madi::EXPECT!(w.claim() == static_cast<std::uint32_t>(i));
    madi::EXPECT!(w.full());
    w.ack(3);
    madi::EXPECT!(w.full()); // base is still 0
    w.ack(0);
    w.ack(1);
    w.ack(2);
    madi::EXPECT!(w.base() == 4u);
    madi::EXPECT!(!w.full());
    madi::EXPECT!(w.outstanding() == 4u);
    w.ack(2); // stale
    madi::EXPECT!(w.base() == 4u);
}

[[=madi::Suite{"channel", "unordered filter"}]] void unordered() {
    using enum sunna::unordered_filter::verdict;
    sunna::unordered_filter f{8};
    madi::EXPECT!(f.classify(3) == fresh);
    f.mark(3);
    madi::EXPECT!(f.classify(3) == duplicate);
    madi::EXPECT!(f.classify(8) == beyond); // window [0, 8)
    f.mark(0);
    f.mark(1);
    f.mark(2);
    madi::EXPECT!(f.classify(2) == duplicate);
    madi::EXPECT!(f.classify(11) == fresh); // window now [4, 12)
}

[[=madi::Suite{"channel", "ordered ring"}]] void ordered() {
    using enum sunna::ordered_ring::verdict;
    sunna::ordered_ring r{4};
    madi::EXPECT!(r.classify(0) == deliver_now);
    madi::EXPECT!(r.classify(2) == stash);
    r.stash(2, 9, 5);
    madi::EXPECT!(r.classify(2) == duplicate);
    madi::EXPECT!(r.classify(4) == beyond);
    madi::EXPECT!(!r.ready().has_value());
    r.advance(); // 0 delivered
    r.advance(); // 1 delivered
    const auto e = r.ready();
    madi::REQUIRE!(e.has_value());
    madi::EXPECT!(e->slab == 9u);
    r.advance();
    madi::EXPECT!(r.stashed() == 0u);
    madi::EXPECT!(r.classify(1) == duplicate);
}

[[=madi::Suite{"channel", "reassembly"}]] void reassembly() {
    using enum sunna::reassembly::status;
    constexpr std::size_t stride = sunna::proto::max_fragment_payload;
    sunna::reassembly r{2, 4 * stride};
    std::vector<std::byte> msg(2 * stride + 10);
    for (std::size_t i = 0; i < msg.size(); ++i)
        msg[i] = static_cast<std::byte>(i * 7);
    auto part = [&](std::uint16_t i) {
        const std::size_t at = i * stride;
        return std::span<const std::byte>(msg).subspan(at, std::min(stride, msg.size() - at));
    };
    const auto total = static_cast<std::uint32_t>(msg.size());
    madi::EXPECT!(r.insert(1, true, {7, 2, 3, total}, part(2), usec{0}).what == incomplete);
    madi::EXPECT!(r.insert(1, true, {7, 2, 3, total}, part(2), usec{0}).what == duplicate);
    madi::EXPECT!(r.insert(1, true, {7, 0, 3, total}, part(0), usec{0}).what == incomplete);
    // A fragment of the wrong length is invalid.
    madi::EXPECT!(r.insert(1, true, {7, 1, 3, total}, part(2), usec{0}).what == invalid);
    auto done = r.insert(1, true, {7, 1, 3, total}, part(1), usec{0});
    madi::REQUIRE!(done.what == complete);
    madi::EXPECT!(std::ranges::equal(done.message, msg));
    r.release(done.slot);

    madi::EXPECT!(r.insert(1, true, {8, 0, 3, total}, part(0), usec{0}).what == incomplete);
    madi::EXPECT!(r.insert(2, true, {9, 0, 3, total}, part(0), usec{0}).what == incomplete);
    madi::EXPECT!(r.insert(3, true, {10, 0, 3, total}, part(0), usec{0}).what == no_slot);
    r.expire(usec{10'000'000}, usec{1});
    madi::EXPECT!(r.active() == 2u);
}
}
