export module sunna:peer;
import hoshino;
import std;
import :api;
import :trace;
import :address;
import :channel;
import :crypto;
import :reliability;
import :transport;
import :wire;

export namespace sunna {
// Datagram submission may touch a nonblocking socket. It cannot allocate,
// wait, throw or dispatch an opaque operation.
inline constexpr auto transport_effects = hoshino::forbid{
    std::meta::effect_class::allocate, std::meta::effect_class::deallocate,
    std::meta::effect_class::blocking, std::meta::effect_class::throws, std::meta::effect_class::unknown};
enum class priority : std::uint8_t { control = 0, high = 1, normal = 2, bulk = 3 };
enum class peer_state : std::uint8_t { closed, connected, timed_out };

struct peer_config {
    [[=hoshino::bound{8,4096,true}]] std::uint32_t max_in_flight = 256;           // reliable frames held for retransmission; also every
                                                 // reliable channel's message window (power of two)
    [[=hoshino::bound{16,4096,true}]] std::uint32_t max_datagrams_in_flight = 256; // power of two
    [[=hoshino::bound{1,proto::max_fragments * proto::max_fragment_payload}]] std::uint32_t max_message_bytes = 64 * 1024;
    [[=hoshino::bound{1,~0u}]] std::uint32_t reassembly_slots = 4; // concurrent fragmented messages (must match the remote)
    [[=hoshino::bound{proto::datagram_budget,~0u}]] std::uint32_t unreliable_queue_bytes = 16 * 1024;
    rtt_limits rtt{};
    congestion_limits congestion{};
    usec ack_delay{0};
    usec keepalive{250'000};
    usec timeout{5'000'000};
    usec fragment_timeout{2'000'000}; // unreliable partial messages
    [[=hoshino::bound{1,proto::max_channels}]] std::uint8_t channels = proto::max_channels;
    bool checksum = true;
    bool pacing = true;
    trace_ref trace{}; // retransmit, rto, loss, backpressure, malformed, rejected, io_error
};

constexpr result<void> validate(const peer_config &c) noexcept {
    if (!hoshino::validate(c))
        return std::unexpected(error::invalid_argument);
    return {};
}

// The exact frame plan used both by session sizing and peer::send.
struct frame_plan {
    bool fragmented;
    std::size_t count, queue_bytes;
};
constexpr frame_plan plan_frames(proto::delivery d, std::size_t bytes) noexcept {
    constexpr auto room = proto::datagram_budget - sizeof(proto::datagram_header);
    const bool fragmented = bytes > room - proto::frame_overhead(d, false);
    const auto count = fragmented ? (bytes + proto::max_fragment_payload - 1) / proto::max_fragment_payload : 1;
    return {fragmented, count, bytes + count * proto::frame_overhead(d, fragmented)};
}

struct peer_stats {
    std::uint64_t datagrams_sent = 0, datagrams_received = 0;
    std::uint64_t bytes_sent = 0, bytes_received = 0;
    std::uint64_t superseded_snapshots{};
    std::uint64_t messages_sent = 0, messages_delivered = 0;
    std::uint64_t retransmits = 0;      // frames sent again
    std::uint64_t losses = 0;           // datagrams declared lost by later acknowledgements
    std::uint64_t timeouts = 0;         // retransmission timeout events
    std::uint64_t duplicates = 0;       // duplicate datagrams received
    std::uint64_t refused = 0;          // datagrams not acknowledged because a frame could not be stored
    std::uint64_t malformed = 0;
    std::uint64_t rejected = 0;         // sealed datagrams failing authentication or replay checks,
                                        // or a plaintext datagram on a sealed connection
    std::uint64_t send_errors = 0;      // the endpoint rejected a datagram
    std::uint64_t pongs_received = 0;   // accepted timestamp echoes
    usec srtt{0}, rttvar{0}, rto{0};
    std::uint32_t cwnd = 0, bytes_in_flight = 0, frames_in_flight = 0;
};

struct transport_pool_config {
    unsigned tx_frames=8192,rx_frames=4096,reassembly_blocks=128,unreliable_bytes=8u<<20;
    unsigned reserved_control_frames=256,per_peer_frame_limit=128;
};
struct transport_pool {
    transport_memory_stats stats{};
    transport_pool_config config;
    transport_blocks tx,rx,assembly,queues;
    transport_pool(transport_pool_config budget,const peer_config& c,detail::allocation_status* status)
        :config(budget),
         tx(budget.tx_frames,proto::datagram_budget-sizeof(proto::datagram_header),stats,status),
         rx(budget.rx_frames,proto::datagram_budget-sizeof(proto::datagram_header),stats,status),
         assembly(budget.reassembly_blocks,c.max_message_bytes,stats,status),
         queues(budget.unreliable_bytes/c.unreliable_queue_bytes,c.unreliable_queue_bytes,stats,status) {}
};
class peer {
    explicit peer(const peer_config &c,detail::allocation_status* status,transport_pool* pool) noexcept
        : config_(c), entries_(c.max_in_flight,status), slab_(c.max_in_flight,frame_max,status,pool?&pool->tx:nullptr),
          free_entries_(c.max_in_flight,status), lanes_{lane(c.max_in_flight,status), lane(c.max_in_flight,status), lane(c.max_in_flight,status),
                                                 lane(c.max_in_flight,status), lane(c.max_in_flight,status)},
          tx_(c.channels,status), frags_(c.reassembly_slots,status), dgrams_(c.max_datagrams_in_flight,status),
          refs_(std::size_t{c.max_datagrams_in_flight} * refs_per_datagram,status), rx_(c.channels,status),
          rx_slab_(c.max_in_flight,frame_max,status,pool?&pool->rx:nullptr), rx_free_(c.max_in_flight,status),
          unreliable_(1,c.unreliable_queue_bytes,status,pool?&pool->queues:nullptr), reassembly_(c.reassembly_slots, c.max_message_bytes,status,pool?&pool->assembly:nullptr),
          staging_(proto::datagram_budget,status), sealed_(proto::max_datagram,status), opened_(proto::datagram_budget,status), rtt_(c.rtt),
          cwnd_(c.congestion) {
        if (status && status->failed) return;
        for (std::uint32_t ch = 0; ch < c.channels; ++ch) {
            tx_[ch].unordered = send_window(c.max_in_flight,status);
            tx_[ch].ordered = send_window(c.max_in_flight,status);
            tx_[ch].backlog = lane(c.max_in_flight,status);
            rx_[ch].ordered = ordered_ring(c.max_in_flight,status);
            rx_[ch].unordered = unordered_filter(c.max_in_flight,status);
        }
        if (status && status->failed) return;
        reset_pools();
        if(pool) { reserve_=pool->config.reserved_control_frames; limit_=pool->config.per_peer_frame_limit; }
    }
    unsigned reserve_{},limit_=~0u;
    template<datagram_endpoint,proto::security> friend class host;
public:
    static result<peer> create(const peer_config& c={}) noexcept {
        validate(c)??;
        detail::allocation_status status;
        peer out(c,&status,nullptr);
        if(status.failed) return std::unexpected(error::allocation_failed);
        return out;
    }
    inline void identify(peer_id self) noexcept { self_ = self; }

    inline void open(const address &remote, std::uint32_t remote_tag, usec now) noexcept {
        reset();
        remote_ = remote;
        remote_tag_ = remote_tag;
        state_ = peer_state::connected;
        last_receive_ = last_send_ = now;
    }
    // Seals every datagram of this connection with AES-128-GCM from now on, and accepts only
    // authentic sealed datagrams. Call after open(), before the first send or receive.
    inline void secure(const session_keys &keys) noexcept {
        seal_ = aes128_gcm(keys.send);
        open_ = aes128_gcm(keys.receive);
        secured_ = true;
        candidate_={};
        probe_expiry_=probe_retry_=usec{};
        tx_packet_=0;
        replay_.reset();
    }
    inline bool secured() const noexcept { return secured_; }

    // Whether a datagram would be accepted as authentic (correct mode and, when sealed, a valid
    // tag). Changes nothing; the host uses it to confirm the keys before reporting a connection.
    inline bool authenticate(const proto::datagram_header &h, std::span<const std::byte> body) noexcept {
        if (!secured_)
            return (h.flags & proto::flag_encrypted) == 0;
        std::uint64_t packet = 0;
        return unseal(h, body, packet).size() != 0 || (body.size() == proto::seal_overhead && authentic_empty_);
    }

    // What a datagram from a new address proved: nothing (rejected: not authentic, or a replay),
    // an authentic packet whose path is still unconfirmed (probing), or a confirmed return trip.
    enum class path_check : std::uint8_t { rejected, probing, migrated };
    // A new address is only a candidate. Require a fresh sealed packet and
    // a round trip there before changing the destination or delivering data.
    // Reliable data that initiated the probe remains unacknowledged.
    template<datagram_endpoint E>
    path_check validate_path(E& io,const address& from,const proto::datagram_header& h,
                             std::span<const std::byte> body,usec now,random_stream& random) noexcept {
        using enum path_check;
        if(!secured_ || state_!=peer_state::connected) return rejected;
        std::uint64_t packet{};
        auto plain=unseal(h,body,packet);
        if((plain.empty() && !authentic_empty_) || !replay_fresh(packet)) return rejected;
        if(from==candidate_ && now<probe_expiry_ && h.kind==proto::packet_kind::pong &&
           plain.size()==sizeof(challenge_) && packet>probe_packet_) {
            std::uint64_t echo{};
            std::memcpy(&echo,plain.data(),sizeof echo);
            if(echo==challenge_) {
                replay_mark(packet);
                remote_=from;
                candidate_={};
                last_receive_=now;
                return migrated;
            }
        }
        // Authentic but not newer than what the current path delivered, or a probe is already out
        // and not yet due again: the address is still a candidate, not a forgery.
        if((replay_.started() && packet<=replay_.newest()) || (now<probe_expiry_ && now<probe_retry_)) return probing;
        replay_mark(packet);
        // Retries to this address must still accept an earlier reply on a slow path.
        if(candidate_!=from || now>=probe_expiry_) {
            candidate_=from;
            probe_packet_=packet;
            challenge_=random.next();
            probe_expiry_=now+usec{3000000};
        }
        probe_retry_=now+usec{250000};
        auto bytes=std::bit_cast<std::array<std::byte,8>>(challenge_);
        transmit(io,header(proto::packet_kind::ping,0),bytes,now,&candidate_);
        return probing;
    }

    template <datagram_endpoint E> inline void send_control_now(E &io, proto::packet_kind kind, usec now) noexcept {
        emit_control(io, kind, {}, now);
    }

    inline peer_state state() const noexcept { return state_; }
    inline const address &remote() const noexcept { return remote_; }
    inline std::uint32_t remote_tag() const noexcept { return remote_tag_; }
    inline bool remote_closed() const noexcept { return remote_closed_; }
    inline std::uint32_t remote_reason() const noexcept { return remote_reason_; }
    inline std::uint32_t local_reason() const noexcept { return disconnect_reason_; }

    // Queues a message. Never sends; flush() does. Fails without side effects when the message
    // cannot be accepted whole.
    inline result<void> send(std::uint8_t channel, proto::delivery d, priority p,
                             std::span<const std::byte> payload,bool snapshot=false) noexcept {
        if (state_ != peer_state::connected)
            return std::unexpected(error::not_connected);
        if (channel >= config_.channels)
            return std::unexpected(error::invalid_argument);
        if (payload.size() > config_.max_message_bytes)
            return std::unexpected(error::message_too_large);
        const bool reliable = d == proto::delivery::reliable_ordered || d == proto::delivery::reliable_unordered;
        const auto plan = plan_frames(d, payload.size());
        const bool fragmented = plan.fragmented;
        const auto count = static_cast<std::uint32_t>(plan.count);
        auto &tx = tx_[channel];

        if (!reliable) {
            if(!unreliable_used_) {
                if(plan.queue_bytes>unreliable_.size() || !unreliable_.available(1))
                    return std::unexpected(error::backpressure);
                unreliable_.acquire(0);
            }
            // Only replace a completely unsent snapshot. Once the first
            // fragment leaves, keep the rest so reassembly can finish.
            if(snapshot && pending_size_ && pending_channel_==channel &&
               unreliable_used_-pending_size_+plan.queue_bytes<=unreliable_.size()) {
                auto after=pending_start_+pending_size_;
                std::memmove(unreliable_.data()+pending_start_,unreliable_.data()+after,unreliable_used_-after);
                unreliable_used_-=pending_size_;pending_size_=0;
                ++stats_.superseded_snapshots;
            }
            if (unreliable_used_ + plan.queue_bytes > unreliable_.size())
                return std::unexpected(error::backpressure);
            if(snapshot) {
                pending_channel_=channel;pending_start_=unreliable_used_;pending_size_=plan.queue_bytes;
            }
            const std::uint32_t seq = d == proto::delivery::sequenced ? tx.sequenced++ : 0;
            const std::uint32_t id = fragmented ? next_message_id_++ : 0;
            for (std::uint32_t i = 0; i < count; ++i) {
                writer w{unreliable_.window(unreliable_used_, unreliable_.size() - unreliable_used_)};
                (void)encode_frame(w, channel, d, seq, fragmented, id, i, count, payload);
                unreliable_used_ += w.size();
            }
            ++stats_.messages_sent;
            return {};
        }

        auto &window = d == proto::delivery::reliable_ordered ? tx.ordered : tx.unordered;
        if (window.full() || free_count_ < count || config_.max_in_flight-free_count_+count>limit_ ||
            !slab_.available(count+(p==priority::control ? 0u : reserve_)))
            return std::unexpected(error::backpressure);
        std::uint32_t frag_slot = none;
        if (fragmented) {
            frag_slot = free_frag_slot();
            if (frag_slot == none)
                return std::unexpected(error::backpressure);
        }
        const std::uint32_t seq = window.claim();
        const std::uint32_t id = fragmented ? next_message_id_++ : 0;
        if (fragmented)
            frags_[frag_slot] = {true, id, channel, d, seq, count};
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::uint32_t e = free_entries_[--free_count_];
            auto &en = entries_[e];
            slab_.acquire(e);
            writer w{slab_.block(e)};
            (void)encode_frame(w, channel, d, seq, fragmented, id, i, count, payload);
            en.active = true;
            en.queued = false;
            en.bytes = static_cast<std::uint16_t>(w.size());
            en.channel = channel;
            en.lane = static_cast<std::uint8_t>(1 + std::to_underlying(p));
            en.delivery = d;
            en.fragment = fragmented;
            en.message_id = id;
            en.seq = seq;
            const std::uint64_t item = pack(e, en.generation);
            if (d == proto::delivery::reliable_ordered && (fragmented || !tx.backlog.empty() || tx.frag_active)) {
                // Waits behind the channel's gate (capacity equals the entry pool: cannot fail).
                (void)tx.backlog.push(item);
            } else {
                // Unordered, or ordered with nothing waiting: straight to the lane.
                en.queued = true;
                (void)lanes_[en.lane].push(item);
            }
        }
        if (fragmented && d == proto::delivery::reliable_ordered)
            pump_backlog(channel);
        ++stats_.messages_sent;
        return {};
    }

    inline void disconnect(std::uint32_t reason) noexcept {
        if (state_ == peer_state::connected) {
            disconnect_reason_ = reason;
            disconnect_pending_ = true;
        }
    }

    // Sends what is due: retransmission timeouts, data, acks, pongs and keepalives.
    template <datagram_endpoint E> [[=transport_effects]] inline result<void> flush(E &io, usec now) noexcept {
        if (state_ != peer_state::connected)
            return {};
        if (disconnect_pending_) {
            const auto body = std::bit_cast<std::array<std::byte, 4>>(disconnect_reason_);
            emit_control(io, proto::packet_kind::disconnect, body, now);
            disconnect_pending_ = false;
            state_ = peer_state::closed;
            return {};
        }
        if (now - last_receive_ > config_.timeout) {
            state_ = peer_state::timed_out;
            return {};
        }
        detect_timeouts(now);
        if (config_.pacing)
            pacer_.refill(now, cwnd_.window(), rtt_.srtt());

        while (can_send_data()) {
            const std::size_t body = assemble();
            if (body == 0)
                break;
            emit_data(io, body, now);
        }
        if (ack_pending_ && now - ack_since_ >= config_.ack_delay)
            emit_control(io, proto::packet_kind::ack, {}, now);
        if (pong_pending_) {
            const auto body = std::bit_cast<std::array<std::byte, 8>>(pong_echo_);
            emit_control(io, proto::packet_kind::pong, body, now);
            pong_pending_ = false;
        }
        if (now - last_send_ >= config_.keepalive) {
            const auto body = std::bit_cast<std::array<std::byte, 8>>(now.count());
            emit_control(io, proto::packet_kind::ping, body, now);
        }
        reassembly_.expire(now, config_.fragment_timeout);
        return {};
    }

    template <class Deliver>
    [[=hoshino::hot]] inline bool receive(const proto::datagram_header &h, std::span<const std::byte> body, usec now,
                        Deliver &&deliver) noexcept {
        if (state_ != peer_state::connected)
            return false;
        if (secured_) {
            std::uint64_t packet = 0;
            const auto plain = unseal(h, body, packet);
            if (plain.size() == 0 && !(body.size() == proto::seal_overhead && authentic_empty_))
                return false;
            if (!replay_fresh(packet)) {
                note(stats_.rejected, trace_kind::rejected);
                return false;
            }
            replay_mark(packet);
            return process(h, plain, now, deliver);
        }
        if (h.flags & proto::flag_encrypted) {
            note(stats_.rejected, trace_kind::rejected);
            return false;
        }
        return process(h, body, now, deliver);
    }

private:
    // receive() after authentication: one function for both paths, so the effect analysis
    // summarizes it once (rebinding `body` instead doubled the analysed graph past its budget).
    template <class Deliver>
    inline bool process(const proto::datagram_header &h, std::span<const std::byte> body, usec now,
                        Deliver &deliver) noexcept {
        last_receive_ = now;
        ++stats_.datagrams_received;
        stats_.bytes_received += sizeof h + body.size() + (secured_?proto::seal_overhead:0);
        if (h.flags & proto::flag_ack)
            process_acks(h.ack_seq, h.ack_bits, now);
        reader r{body};
        std::uint64_t stamp = 0;
        switch (h.kind) {
        case proto::packet_kind::data:
            receive_data(h.sequence, body, now, deliver);
            break;
        case proto::packet_kind::ping:
            if (r.read(stamp)) {
                pong_echo_ = stamp;
                pong_pending_ = true;
            }
            break;
        case proto::packet_kind::pong:
            if (r.read(stamp) && stamp <= now.count()) {
                ++stats_.pongs_received;
                rtt_.sample(now - usec{stamp});
            }
            break;
        case proto::packet_kind::disconnect:
            if (std::uint32_t why = 0; r.read(why))
                remote_reason_ = why;
            remote_closed_ = true;
            state_ = peer_state::closed;
            break;
        default:
            break;
        }
        return true;
    }

public:
    inline peer_stats stats() const noexcept {
        peer_stats s = stats_;
        s.srtt = rtt_.srtt();
        s.rttvar = rtt_.rttvar();
        s.rto = rtt_.rto();
        s.cwnd = cwnd_.window();
        s.bytes_in_flight = bytes_in_flight_;
        s.frames_in_flight = config_.max_in_flight - free_count_;
        return s;
    }

private:
    static constexpr std::size_t frame_max = proto::datagram_budget - sizeof(proto::datagram_header);
    static constexpr std::uint32_t refs_per_datagram = 32;
    static constexpr std::uint32_t none = ~0u;
    static constexpr std::size_t retransmit_lane = 0;

    class lane {
    public:
        lane() = default;
        explicit lane(std::uint32_t capacity,detail::allocation_status* status=nullptr) : items_(capacity,status), mask_(capacity - 1) {}
        inline bool push(std::uint64_t v) noexcept {
            if (count_ > mask_)
                return false;
            items_[(head_ + count_++) & mask_] = v;
            return true;
        }
        inline bool empty() const noexcept { return count_ == 0; }
        inline std::uint64_t front() const noexcept { return items_[head_ & mask_]; }
        inline void pop() noexcept {
            ++head_;
            --count_;
        }
        inline void clear() noexcept { head_ = count_ = 0; }

    private:
        detail::fixed_array<std::uint64_t> items_;
        std::uint32_t mask_ = 0, head_ = 0, count_ = 0;
    };

    struct entry {
        std::uint32_t generation = 0;
        std::uint32_t seq = 0, message_id = 0;
        std::uint16_t bytes = 0;
        std::uint8_t channel = 0, lane = 0;
        proto::delivery delivery{};
        bool active = false, queued = false, fragment = false;
    };
    struct tx_channel {
        std::uint32_t sequenced = 0;
        send_window unordered, ordered;
        lane backlog;            // ordered frames waiting for the channel's gate
        bool frag_active = false; // an ordered fragmented message is released and unacknowledged
    };
    struct frag_message {
        bool active = false;
        std::uint32_t message_id = 0;
        std::uint8_t channel = 0;
        proto::delivery delivery{};
        std::uint32_t seq = 0;
        std::uint32_t remaining = 0;
    };
    struct datagram {
        std::uint32_t seq = 0, bytes = 0;
        usec sent{0};
        std::uint16_t refs = 0;
        bool active = false;
    };
    struct rx_channel {
        ordered_ring ordered;
        unordered_filter unordered;
        sequenced_filter sequenced;
    };

    static constexpr std::uint64_t pack(std::uint32_t e, std::uint32_t gen) noexcept { return std::uint64_t{gen} << 32 | e; }

    static inline aes128_gcm::nonce nonce(std::uint64_t packet) noexcept {
        aes128_gcm::nonce n{};
        std::memcpy(n.data() + 4, &packet, sizeof packet);
        return n;
    }
    // Opens a sealed body into opened_. Returns the plaintext, or an empty span when the datagram
    // is not authentic (authentic_empty_ distinguishes an authentic empty body).
    inline std::span<const std::byte> unseal(const proto::datagram_header &h, std::span<const std::byte> body,
                                             std::uint64_t &packet) noexcept {
        authentic_empty_ = false;
        if ((h.flags & proto::flag_encrypted) == 0 || body.size() < proto::seal_overhead ||
            body.size() > proto::seal_overhead + proto::datagram_budget) {
            note(stats_.rejected, trace_kind::rejected);
            return {};
        }
        std::memcpy(&packet, body.data(), sizeof packet);
        const std::size_t n = body.size() - proto::seal_overhead;
        aes128_gcm::tag t;
        std::memcpy(t.data(), body.data() + sizeof packet + n, t.size());
        const auto head = std::bit_cast<std::array<std::byte, sizeof h>>(h);
        const std::span<const std::byte> cipher(body.data() + sizeof packet, n);
        if (!open_.open(nonce(packet), head, cipher, t, opened_.window(0, n))) {
            note(stats_.rejected, trace_kind::rejected);
            return {};
        }
        authentic_empty_ = n == 0;
        return opened_.window(0, n);
    }
    // Packets more than 511 behind the newest are refused as replays.
    inline bool replay_fresh(std::uint64_t packet) const noexcept {
        return replay_.classify(packet) == hoshino::window_verdict::fresh;
    }
    inline void replay_mark(std::uint64_t packet) noexcept { (void)replay_.mark(packet); }

    inline void note(std::uint64_t &counter, trace_kind kind, std::uint64_t value = 0) noexcept {
        ++counter;
        trace_.on_trace(trace_event{kind, self_, value});
    }

    inline void reset() noexcept {
        slab_.reset(); rx_slab_.reset(); unreliable_.reset();
        for (auto &e : entries_) {
            e.active = e.queued = false;
            ++e.generation;
        }
        for (auto &l : lanes_)
            l.clear();
        for (auto &t : tx_) {
            t.sequenced = 0;
            t.unordered.reset();
            t.ordered.reset();
            t.backlog.clear();
            t.frag_active = false;
        }
        for (auto &f : frags_)
            f.active = false;
        for (auto &d : dgrams_)
            d.active = false;
        for (auto &r : rx_) {
            r.ordered.reset();
            r.unordered.reset();
            r.sequenced = {};
        }
        reassembly_.reset();
        next_message_id_ = next_seq_ = oldest_ = highest_acked_ = 0;
        any_acked_ = false;
        timeout_end_ = 0;
        bytes_in_flight_ = 0;
        acks_.reset();
        ack_pending_ = false;
        ack_since_ = usec{0};
        unreliable_used_ = 0;pending_size_=0;
        rtt_ = rtt_estimator(config_.rtt);
        cwnd_ = congestion_window(config_.congestion);
        pacer_ = pacer{};
        last_receive_ = last_send_ = usec{0};
        pong_pending_ = disconnect_pending_ = remote_closed_ = false;
        pong_echo_ = 0;
        disconnect_reason_ = remote_reason_ = 0;
        stats_ = {};
        secured_ = authentic_empty_ = false;
        candidate_={};
        probe_expiry_=probe_retry_=usec{};
        tx_packet_=0;
        replay_.reset();
        remote_ = {};
        remote_tag_ = 0;
        state_ = peer_state::closed;
        reset_pools();
    }

    inline void reset_pools() noexcept {
        for (std::uint32_t i = 0; i < config_.max_in_flight; ++i) {
            free_entries_[i] = config_.max_in_flight - 1 - i;
            rx_free_[i] = config_.max_in_flight - 1 - i;
        }
        free_count_ = rx_free_count_ = config_.max_in_flight;
    }

    inline std::uint32_t free_frag_slot() const noexcept {
        for (std::uint32_t i = 0; i < frags_.size(); ++i)
            if (!frags_[i].active)
                return i;
        return none;
    }

    static inline result<void> encode_frame(writer &w, std::uint8_t channel, proto::delivery d, std::uint32_t seq,
                                            bool fragmented, std::uint32_t id, std::uint32_t index,
                                            std::uint32_t count, std::span<const std::byte> payload) noexcept {
        std::span<const std::byte> part = payload;
        if (fragmented) {
            const std::size_t at = std::size_t{index} * proto::max_fragment_payload;
            part = std::span<const std::byte>(payload.data() + at,
                                              std::min(proto::max_fragment_payload, payload.size() - at));
        }
        auto ok = w.put(proto::frame_header{proto::make_control(d, fragmented), channel,
                                            static_cast<std::uint16_t>(part.size())});
        if (ok && d != proto::delivery::unreliable)
            ok = w.put(seq);
        if (ok && fragmented)
            ok = w.put(proto::fragment_header{id, static_cast<std::uint16_t>(index), static_cast<std::uint16_t>(count),
                                              static_cast<std::uint32_t>(payload.size())});
        if (ok)
            ok = w.put_bytes(part);
        return ok;
    }

    inline void pump_backlog(std::uint8_t channel) noexcept {
        auto &tx = tx_[channel];
        while (!tx.backlog.empty() && !tx.frag_active) {
            const std::uint64_t item = tx.backlog.front();
            auto &en = entries_[static_cast<std::uint32_t>(item)];
            if (en.fragment) {
                if (tx.ordered.base() != en.seq)
                    return;
                const std::uint32_t id = en.message_id;
                while (!tx.backlog.empty()) {
                    const std::uint64_t f = tx.backlog.front();
                    auto &fe = entries_[static_cast<std::uint32_t>(f)];
                    if (!fe.fragment || fe.message_id != id)
                        break;
                    tx.backlog.pop();
                    fe.queued = true;
                    (void)lanes_[fe.lane].push(f);
                }
                tx.frag_active = true;
                return;
            }
            tx.backlog.pop();
            en.queued = true;
            (void)lanes_[en.lane].push(item);
        }
    }

    inline bool can_send_data() const noexcept {
        if (dgrams_[next_seq_ & (config_.max_datagrams_in_flight - 1)].active)
            return false;
        if (bytes_in_flight_ != 0 && bytes_in_flight_ + proto::datagram_budget > cwnd_.window())
            return false;
        return !config_.pacing || pacer_.ready();
    }

    // Packs frames into staging_ after the header; returns the body size (0: nothing to send).
    inline std::size_t assemble() noexcept {
        auto body = staging_.window(sizeof(proto::datagram_header), frame_max);
        std::size_t used = 0;
        std::uint32_t refs = 0;
        const std::size_t ref_base = std::size_t{next_seq_ & (config_.max_datagrams_in_flight - 1)} * refs_per_datagram;
        for (auto &l : lanes_) {
            while (!l.empty() && refs < refs_per_datagram) {
                const std::uint64_t item = l.front();
                auto &en = entries_[static_cast<std::uint32_t>(item)];
                if (!en.active || en.generation != static_cast<std::uint32_t>(item >> 32) || !en.queued) {
                    l.pop(); // acknowledged or re-queued since; stale
                    continue;
                }
                if (used + en.bytes > frame_max)
                    break;
                hoshino::copy_bytes_avx512(body.data() + used,
                                   slab_.block(static_cast<std::uint32_t>(item)).data(), en.bytes);
                used += en.bytes;
                en.queued = false;
                refs_[ref_base + refs++] = item;
                l.pop();
            }
        }
        // Unreliable frames, oldest first, as many as fit.
        std::size_t taken = 0;
        while (taken < unreliable_used_) {
            reader r{unreliable_.window(taken, unreliable_used_ - taken)};
            proto::frame_header fh;
            if (!r.read(fh))
                break;
            const std::size_t size = proto::frame_overhead(proto::delivery_of(fh.control),
                                                           proto::is_fragmented(fh.control)) + fh.length;
            if (used + size > frame_max)
                break;
            hoshino::copy_bytes_avx512(body.data() + used, unreliable_.data() + taken, size);
            used += size;
            taken += size;
        }
        if (taken != 0) {
            if(pending_size_) {
                if(taken>pending_start_) pending_size_=0;
                else pending_start_-=taken;
            }
            const std::size_t rest = unreliable_used_ - taken;
            std::memmove(unreliable_.data(), unreliable_.data() + taken, rest);
            unreliable_used_ = rest;
            if(!rest) unreliable_.release(0);
        }
        dgrams_[next_seq_ & (config_.max_datagrams_in_flight - 1)].refs = static_cast<std::uint16_t>(refs);
        return used;
    }

    inline proto::datagram_header header(proto::packet_kind kind, std::uint32_t seq) const noexcept {
        proto::datagram_header h{remote_tag_, seq, acks_.words(), acks_.newest(), kind, 0, 0};
        if (acks_.started())
            h.flags |= proto::flag_ack;
        if (config_.checksum)
            h.flags |= proto::flag_checksum;
        return h;
    }

    template <datagram_endpoint E> inline void transmit(E &io, proto::datagram_header h, std::span<const std::byte> body,
                                                         usec now,const address* probe=nullptr) noexcept {
        if (secured_) {
            // The GCM tag authenticates header and body; the checksum would add nothing.
            h.flags = static_cast<std::uint8_t>((h.flags & ~proto::flag_checksum) | proto::flag_encrypted);
            h.check = 0;
            const auto head = std::bit_cast<std::array<std::byte, sizeof h>>(h);
            const std::uint64_t packet = tx_packet_++;
            std::memcpy(sealed_.data(), &packet, sizeof packet);
            aes128_gcm::tag t;
            seal_.seal(nonce(packet), head, body, sealed_.window(sizeof packet, body.size()), t);
            hoshino::copy_bytes_avx512(sealed_.data() + sizeof packet + body.size(), t.data(), t.size());
            if (!io.send(probe?*probe:remote_, head, sealed_.window(0, sizeof packet + body.size() + t.size())))
                note(stats_.send_errors, trace_kind::io_error);
        } else {
            if (config_.checksum)
                h.check = datagram_checksum(h, body);
            const auto head = std::bit_cast<std::array<std::byte, sizeof h>>(h);
            if (!io.send(remote_, head, body))
                note(stats_.send_errors, trace_kind::io_error);
        }
        ++stats_.datagrams_sent;
        stats_.bytes_sent += sizeof h + body.size() + (secured_?proto::seal_overhead:0);
        if(probe) return;
        last_send_ = now;
        ack_pending_ = false;
    }

    template <datagram_endpoint E> inline void emit_data(E &io, std::size_t body, usec now) noexcept {
        const std::uint32_t seq = next_seq_++;
        auto &d = dgrams_[seq & (config_.max_datagrams_in_flight - 1)];
        d.seq = seq;
        d.bytes = static_cast<std::uint32_t>(sizeof(proto::datagram_header) + body);
        d.sent = now;
        d.active = true;
        bytes_in_flight_ += d.bytes;
        if (config_.pacing)
            pacer_.spend(d.bytes);
        transmit(io, header(proto::packet_kind::data, seq), staging_.window(sizeof(proto::datagram_header), body), now);
    }

    template <datagram_endpoint E>
    inline void emit_control(E &io, proto::packet_kind kind, std::span<const std::byte> body, usec now) noexcept {
        // Control datagrams carry the next data sequence but do not consume it.
        transmit(io, header(kind, next_seq_), body, now);
    }


    inline void process_acks(std::uint32_t ack_seq, const proto::ack_window& words, usec now) noexcept {
        if (!seq_gt(next_seq_, ack_seq))
            return; // acknowledges something never sent
        const std::uint32_t mask = config_.max_datagrams_in_flight - 1;
        auto &newest = dgrams_[ack_seq & mask];
        if (newest.active && newest.seq == ack_seq) {
            rtt_.sample(now - newest.sent);
            ack_datagram(newest);
        }
        for(unsigned w=0;w<words.size();++w) for(auto bits=words[w];bits;) {
            const unsigned i = w*64 + std::countr_zero(bits);
            bits &= bits - 1;
            const std::uint32_t s = ack_seq - 1u - static_cast<std::uint32_t>(i);
            auto &d = dgrams_[s & mask];
            if (d.active && d.seq == s)
                ack_datagram(d);
        }
        if (!any_acked_ || seq_gt(ack_seq, highest_acked_))
            highest_acked_ = ack_seq;
        any_acked_ = true;
        // Fast retransmit: a datagram three or more sequences older than the newest acknowledged
        // one is lost.
        while (seq_gt(next_seq_, oldest_)) {
            auto &d = dgrams_[oldest_ & mask];
            if (!d.active || d.seq != oldest_) {
                ++oldest_;
                continue;
            }
            if (seq_diff(highest_acked_, oldest_) < 3)
                break;
            note(stats_.losses, trace_kind::loss);
            cwnd_.on_loss(oldest_, next_seq_ - 1u);
            lose_datagram(d);
            ++oldest_;
        }
    }

    inline void detect_timeouts(usec now) noexcept {
        const std::uint32_t mask = config_.max_datagrams_in_flight - 1;
        // Backoff applies to the next flight. Keep the deadline for other
        // datagrams already in flight, including ones sent a tick later.
        const auto rto = rtt_.rto();
        const auto prior_rto = std::min(flight_rto_, rto);
        bool fired = false;
        if (!seq_gt(timeout_end_, oldest_))
            timeout_end_ = oldest_;
        for (std::uint32_t s = oldest_; seq_gt(next_seq_, s); ++s) {
            auto &d = dgrams_[s & mask];
            if (d.active && d.seq == s) {
                const bool prior = seq_gt(timeout_end_, s);
                if (now - d.sent < (prior ? prior_rto : rto))
                    continue;
                lose_datagram(d);
                fired |= !prior;
            }
            if (s == oldest_)
                ++oldest_;
        }
        if (fired) {
            timeout_end_ = next_seq_;
            flight_rto_ = rto;
            note(stats_.timeouts, trace_kind::rto);
            rtt_.on_timeout();
            cwnd_.on_timeout(next_seq_ - 1u);
        }
    }

    inline void ack_datagram(datagram &d) noexcept {
        d.active = false;
        bytes_in_flight_ -= d.bytes;
        cwnd_.on_ack(d.bytes);
        const std::size_t base = std::size_t{d.seq & (config_.max_datagrams_in_flight - 1)} * refs_per_datagram;
        for (std::uint32_t i = 0; i < d.refs; ++i) {
            const std::uint64_t item = refs_[base + i];
            const auto e = static_cast<std::uint32_t>(item);
            auto &en = entries_[e];
            if (en.active && en.generation == static_cast<std::uint32_t>(item >> 32))
                ack_entry(e);
        }
    }

    inline void lose_datagram(datagram &d) noexcept {
        d.active = false;
        bytes_in_flight_ -= d.bytes;
        const std::size_t base = std::size_t{d.seq & (config_.max_datagrams_in_flight - 1)} * refs_per_datagram;
        for (std::uint32_t i = 0; i < d.refs; ++i) {
            const std::uint64_t item = refs_[base + i];
            auto &en = entries_[static_cast<std::uint32_t>(item)];
            if (en.active && en.generation == static_cast<std::uint32_t>(item >> 32) && !en.queued) {
                en.queued = true;
                (void)lanes_[retransmit_lane].push(item);
                note(stats_.retransmits, trace_kind::retransmit);
            }
        }
    }

    inline void ack_entry(std::uint32_t e) noexcept {
        auto &en = entries_[e];
        en.active = false;
        ++en.generation;
        slab_.release(e);
        free_entries_[free_count_++] = e;
        auto &tx = tx_[en.channel];
        auto &window = en.delivery == proto::delivery::reliable_ordered ? tx.ordered : tx.unordered;
        if (en.fragment) {
            for (std::uint32_t i = 0; i < frags_.size(); ++i) {
                auto &f = frags_[i];
                if (!f.active || f.message_id != en.message_id || f.channel != en.channel)
                    continue;
                if (--f.remaining == 0) {
                    f.active = false;
                    window.ack(f.seq);
                    if (f.delivery == proto::delivery::reliable_ordered)
                        tx.frag_active = false;
                }
                break;
            }
        } else {
            window.ack(en.seq);
        }
        if (!tx.backlog.empty())
            pump_backlog(en.channel);
    }


    // Datagrams older than the acknowledgement history count as unseen.
    inline bool seen_datagram(std::uint32_t seq) const noexcept {
        return acks_.classify(seq) == hoshino::window_verdict::duplicate;
    }
    inline void record_datagram(std::uint32_t seq) noexcept { (void)acks_.mark(seq); }

    template <class Deliver>
    inline void receive_data(std::uint32_t seq, std::span<const std::byte> body, usec now, Deliver &deliver) noexcept {
        if (seen_datagram(seq)) {
            ++stats_.duplicates;
            mark_ack(now); // our ack may have been lost; say it again
            return;
        }
        reader r{body};
        bool accept_all = true;
        while (r.remaining() != 0) {
            proto::frame_header fh;
            if (!r.read(fh) || fh.channel >= config_.channels ||
                (fh.control & ~(proto::control_delivery_mask | proto::control_fragmented))) {
                note(stats_.malformed, trace_kind::malformed);
                return; // not acknowledged; a correct sender never produces this
            }
            const auto d = proto::delivery_of(fh.control);
            std::uint32_t mseq = 0;
            if (d != proto::delivery::unreliable && !r.read(mseq)) {
                note(stats_.malformed, trace_kind::malformed);
                return;
            }
            const bool fragmented = proto::is_fragmented(fh.control);
            proto::fragment_header frag{};
            if (fragmented && !r.read(frag)) {
                note(stats_.malformed, trace_kind::malformed);
                return;
            }
            std::span<const std::byte> payload;
            if (!r.read_bytes(fh.length, payload)) {
                note(stats_.malformed, trace_kind::malformed);
                return;
            }
            if (!accept_frame(fh, mseq, frag, payload, now, deliver))
                accept_all = false;
        }
        if (!accept_all) {
            note(stats_.refused, trace_kind::backpressure);
            return;
        }
        record_datagram(seq);
        mark_ack(now);
    }

    inline void mark_ack(usec now) noexcept {
        if (!ack_pending_)
            ack_since_ = now;
        ack_pending_ = true;
    }

    template <class Deliver> inline void hand_over(std::uint8_t channel, proto::delivery d, std::span<const std::byte> m,
                                                   Deliver &deliver) noexcept {
        ++stats_.messages_delivered;
        deliver(channel, d, m);
    }

    // Returns false when the frame cannot be stored now (the datagram must not be acknowledged).
    template <class Deliver>
    inline bool accept_frame(proto::frame_header header, std::uint32_t mseq, const proto::fragment_header &fragment,
                             std::span<const std::byte> payload, usec now, Deliver &deliver) noexcept {
        const auto channel = header.channel;
        const auto d = proto::delivery_of(header.control);
        auto &rx = rx_[channel];
        using enum proto::delivery;
        match (header) {
        case {.unreliable: auto fragmented} or {.sequenced: auto fragmented} => {
            if (!fragmented) {
                if (d == unreliable || rx.sequenced.accept(mseq))
                    hand_over(channel, d, payload, deliver);
                return true;
            }
            const auto o = reassembly_.insert(channel, false, fragment, payload, now);
            if (o.what == reassembly::status::complete) {
                if (d == unreliable || rx.sequenced.accept(mseq))
                    hand_over(channel, d, o.message, deliver);
                reassembly_.release(o.slot);
            }
            return true; // unreliable data is never retried, so never refuse it
        }
        case {.reliable_unordered: auto fragmented} => {
            match (rx.unordered.classify(mseq)) {
            case unordered_filter::verdict::duplicate => return true;
            case unordered_filter::verdict::beyond => return false;
            case unordered_filter::verdict::fresh => {}
            }
            if (!fragmented) {
                rx.unordered.mark(mseq);
                hand_over(channel, d, payload, deliver);
                return true;
            }
            return reliable_fragment(channel, d, mseq, fragment, payload, now, deliver);
        }
        case {.reliable_ordered: auto fragmented} => {
            match (rx.ordered.classify(mseq)) {
            case ordered_ring::verdict::duplicate => {
                return true;
            }
            case ordered_ring::verdict::beyond => {
                return false;
            }
            case ordered_ring::verdict::deliver_now => {
                if (fragmented)
                    return reliable_fragment(channel, d, mseq, fragment, payload, now, deliver);
                hand_over(channel, d, payload, deliver);
                rx.ordered.advance();
                drain_ordered(channel, deliver);
                return true;
            }
            case ordered_ring::verdict::stash => {
                // The sender releases a fragmented ordered message only when it is next, so a
                // stashed fragment means a misbehaving sender.
                if (fragmented || rx_free_count_ == 0 || payload.size() > frame_max || !rx_slab_.available(1))
                    return false;
                const std::uint32_t s = rx_free_[--rx_free_count_];
                rx_slab_.acquire(s);
                hoshino::copy_bytes_avx512(rx_slab_.block(s).data(), payload.data(), payload.size());
                rx.ordered.stash(mseq, s, static_cast<std::uint16_t>(payload.size()));
                return true;
            }
            }
        }
        }
        return false;
    }

    template <class Deliver>
    inline bool reliable_fragment(std::uint8_t channel, proto::delivery d, std::uint32_t mseq,
                                  const proto::fragment_header &frag, std::span<const std::byte> payload, usec now,
                                  Deliver &deliver) noexcept {
        const auto o = reassembly_.insert(channel, true, frag, payload, now);
        match (o.what) {
        case reassembly::status::no_slot => return false;
        case reassembly::status::invalid => {
            note(stats_.malformed, trace_kind::malformed);
            return false;
        }
        case reassembly::status::incomplete or reassembly::status::duplicate => return true;
        case reassembly::status::complete => {}
        }
        auto &rx = rx_[channel];
        if (d == proto::delivery::reliable_unordered) {
            rx.unordered.mark(mseq);
            hand_over(channel, d, o.message, deliver);
            reassembly_.release(o.slot);
            return true;
        }
        hand_over(channel, d, o.message, deliver);
        reassembly_.release(o.slot);
        rx.ordered.advance();
        drain_ordered(channel, deliver);
        return true;
    }

    template <class Deliver> inline void drain_ordered(std::uint8_t channel, Deliver &deliver) noexcept {
        auto &ring = rx_[channel].ordered;
        while (const auto e = ring.ready()) {
            hand_over(channel, proto::delivery::reliable_ordered, rx_slab_.block(e->slab).first(e->length),
                      deliver);
            rx_slab_.release(e->slab);
            rx_free_[rx_free_count_++] = e->slab;
            ring.advance();
        }
    }

    peer_config config_;
    address candidate_{};
    usec probe_expiry_{},probe_retry_{};
    std::uint64_t challenge_{},probe_packet_{};
    address remote_{};
    std::uint32_t remote_tag_ = 0;
    peer_state state_ = peer_state::closed;
    bool remote_closed_ = false;

    detail::fixed_array<entry> entries_;
    payload_slots slab_;
    detail::fixed_array<std::uint32_t> free_entries_;
    std::uint32_t free_count_ = 0;
    std::array<lane, 5> lanes_; // retransmissions, then priority control..bulk
    detail::fixed_array<tx_channel> tx_;
    detail::fixed_array<frag_message> frags_;
    std::uint32_t next_message_id_ = 0;
    detail::fixed_array<datagram> dgrams_;
    detail::fixed_array<std::uint64_t> refs_;
    std::uint32_t next_seq_ = 0, oldest_ = 0, highest_acked_ = 0;
    bool any_acked_ = false;
    std::uint32_t timeout_end_ = 0;
    usec flight_rto_{};
    std::uint32_t bytes_in_flight_ = 0;

    detail::fixed_array<rx_channel> rx_;
    payload_slots rx_slab_;
    detail::fixed_array<std::uint32_t> rx_free_;
    std::uint32_t rx_free_count_ = 0;
    // Bit i: datagram newest - 1 - i arrived (the header's ack_bits layout).
    hoshino::sliding_window<proto::ack_history, hoshino::window_anchor::newest, std::uint32_t> acks_;
    bool ack_pending_ = false;
    usec ack_since_{0};

    // Unreliable and sequenced frames, encoded, oldest first.
    payload_slots unreliable_;
    std::size_t pending_start_{},pending_size_{};
    std::uint8_t pending_channel_{};
    std::size_t unreliable_used_ = 0;

    reassembly reassembly_;
    detail::fixed_array<std::byte> staging_;

    // Sealing. Both directions' AES-GCM keys and the packet-number state.
    detail::fixed_array<std::byte> sealed_, opened_;
    aes128_gcm seal_, open_;
    bool secured_ = false, authentic_empty_ = false;
    std::uint64_t tx_packet_=0;
    hoshino::sliding_window<511, hoshino::window_anchor::newest, std::uint64_t> replay_; // ages 0..511

    rtt_estimator rtt_;
    congestion_window cwnd_;
    pacer pacer_{};

    usec last_receive_{0}, last_send_{0};
    bool pong_pending_ = false;
    std::uint64_t pong_echo_ = 0;
    bool disconnect_pending_ = false;
    std::uint32_t disconnect_reason_ = 0;
    std::uint32_t remote_reason_ = 0;

    trace_ref trace_ = config_.trace;
    peer_id self_{};
    peer_stats stats_{};
};
// Check after all helpers in the class have definitions.
consteval {
    hoshino::hot.on_function_defined(^^peer::send);
}

}
