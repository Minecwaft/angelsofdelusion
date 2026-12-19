export module sunna:reliability;
import hoshino;
import std;
import :api;
import :wire;

export namespace sunna {
struct rtt_limits {
    usec initial{100'000};
    usec min{15'000};
    usec max{1'000'000};
};
struct congestion_limits {
    std::uint32_t initial = 64 * 1024;
    std::uint32_t min = 4 * proto::datagram_budget;
    std::uint32_t max = 1024 * 1024;
};

// Jacobson/Karels (RFC 6298). Every datagram is sent exactly once (frames are retransmitted in
// new datagrams), so every acknowledgement gives an unambiguous sample; Karn's rule is implicit.
class rtt_estimator {
public:
    using limits = rtt_limits;
    constexpr explicit rtt_estimator(limits l = {}) noexcept : limits_(l), rto_(l.initial) {}

    constexpr void sample(usec rtt) noexcept {
        const auto r = static_cast<std::int64_t>(rtt.count());
        if (!have_sample_) {
            srtt_ = r;
            rttvar_ = r / 2;
            have_sample_ = true;
        } else {
            const std::int64_t err = r > srtt_ ? r - srtt_ : srtt_ - r;
            rttvar_ = (3 * rttvar_ + err) / 4;
            srtt_ = (7 * srtt_ + r) / 8;
        }
        backoff_ = 0;
        update();
    }
    // A retransmission timeout fired: double the RTO once for this event.
    constexpr void on_timeout() noexcept {
        if (backoff_ < 6)
            ++backoff_;
        update();
    }

    constexpr usec srtt() const noexcept { return have_sample_ ? usec{static_cast<std::uint64_t>(srtt_)} : limits_.initial; }
    constexpr usec rttvar() const noexcept { return usec{static_cast<std::uint64_t>(rttvar_)}; }
    constexpr usec rto() const noexcept { return rto_; }
    constexpr bool has_sample() const noexcept { return have_sample_; }

private:
    constexpr void update() noexcept {
        std::uint64_t base = limits_.initial.count();
        if (have_sample_) {
            // RFC 6298 uses 4 * rttvar; the floor keeps a stable LAN link from timing out on jitter.
            base = static_cast<std::uint64_t>(srtt_ + std::max<std::int64_t>(4 * rttvar_, 10'000));
        }
        base <<= backoff_;
        rto_ = std::clamp(usec{base}, limits_.min, limits_.max);
    }

    limits limits_;
    std::int64_t srtt_ = 0, rttvar_ = 0;
    std::uint32_t backoff_ = 0;
    bool have_sample_ = false;
    usec rto_;
};
consteval {
    hoshino::pure.on_function_defined(^^rtt_estimator::sample);
    hoshino::pure.on_function_defined(^^rtt_estimator::on_timeout);
}


// Window-based congestion control in bytes (NewReno-style, RFC 5681 shape).
class congestion_window {
public:
    using limits = congestion_limits;
    constexpr explicit congestion_window(limits l = {}) noexcept
        : limits_(l), cwnd_(l.initial), ssthresh_(l.max) {}

    [[=hoshino::pure]] constexpr void on_ack(std::uint32_t bytes) noexcept {
        if (cwnd_ < ssthresh_)
            cwnd_ += bytes; // slow start
        else
            cwnd_ += std::max<std::uint32_t>(1, static_cast<std::uint32_t>(
                                                    std::uint64_t{proto::datagram_budget} * bytes / cwnd_));
        cwnd_ = std::min(cwnd_, limits_.max);
    }
    // A loss detected by later acknowledgements. `seq` is the lost datagram, `newest` the newest
    // datagram sent so far: one reduction per window of data.
    [[=hoshino::pure]] constexpr bool on_loss(std::uint32_t seq, std::uint32_t newest) noexcept {
        if (in_recovery_ && !seq_gt(seq, recovery_point_))
            return false;
        ssthresh_ = std::max(cwnd_ / 2, limits_.min);
        cwnd_ = ssthresh_;
        in_recovery_ = true;
        recovery_point_ = newest;
        return true;
    }
    [[=hoshino::pure]] constexpr void on_timeout(std::uint32_t newest) noexcept {
        ssthresh_ = std::max(cwnd_ / 2, limits_.min);
        cwnd_ = limits_.min;
        in_recovery_ = true;
        recovery_point_ = newest;
    }

    constexpr std::uint32_t window() const noexcept { return cwnd_; }
    constexpr std::uint32_t ssthresh() const noexcept { return ssthresh_; }

private:
    limits limits_;
    std::uint32_t cwnd_, ssthresh_;
    std::uint32_t recovery_point_ = 0;
    bool in_recovery_ = false;
};

// Token bucket: refills at `2 * window / srtt` and holds up to `burst` bytes. A sender may start
// a datagram while the bucket is positive (it may go negative by one datagram).
class pacer {
public:
    constexpr explicit pacer(std::uint32_t burst = 16 * proto::datagram_budget) noexcept
        : burst_(burst), tokens_(static_cast<std::int64_t>(burst)) {}

    [[=hoshino::pure]] constexpr void refill(usec now, std::uint32_t window, usec srtt) noexcept {
        if (now > last_) {
            const std::uint64_t elapsed = (now - last_).count();
            const std::uint64_t per_rtt = std::max<std::uint64_t>(srtt.count(), 1);
            tokens_ += static_cast<std::int64_t>(elapsed * 2u * window / per_rtt);
            tokens_ = std::min<std::int64_t>(tokens_, std::max<std::int64_t>(burst_, window / 2));
        }
        last_ = now;
    }
    constexpr bool ready() const noexcept { return tokens_ > 0; }
    [[=hoshino::pure]] constexpr void spend(std::uint32_t bytes) noexcept { tokens_ -= bytes; }

private:
    std::uint32_t burst_;
    std::int64_t tokens_;
    usec last_{0};
};
}
