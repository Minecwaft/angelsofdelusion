export module sunna:host;
import std;
import hoshino;
import :api;
import :trace;
import :address;
import :crypto;
import :peer;
import :transport;
import :wire;

namespace sunna::detail {
inline constexpr std::uint32_t no_slot = ~0u;
}

export namespace sunna {
using security = proto::security;

struct host_config {
    [[=hoshino::bound{1,65535}]] std::uint32_t max_peers = 64;
    peer_config peer{};
    // Optional admission budget for simultaneous connections including handshakes.
    std::uint32_t engine_budget = 0;
    std::optional<transport_pool_config> pool{};
    bool accept_incoming = true; // server role: answer syn and accept connections
    std::uint64_t fingerprint = protocol_fingerprint;
    usec handshake_timeout{3'000'000};
    [[=hoshino::bound{1,~0ull}]] usec handshake_retry{250'000};
    [[=hoshino::bound{1,~0u}]] std::uint32_t max_receive_per_service = 4096;
    trace_ref trace{};
    // Sealed hosts only. Confirm the return path before changing a remote address.
    bool allow_migration=false;
    std::optional<public_key> server_key{}; // client role: refuse servers with any other key
    std::optional<private_key> identity{};  // a saved identity (ecdh_key::save) instead of a new one
};

constexpr result<void> validate(const host_config &c) noexcept {
    if (!hoshino::validate(c) || c.engine_budget>c.max_peers)
        return std::unexpected(error::invalid_argument);
    if (case {auto b} = c.pool) {
        if(!b.rx_frames || !b.reassembly_blocks || c.peer.unreliable_queue_bytes>b.unreliable_bytes ||
           !b.per_peer_frame_limit || b.reserved_control_frames>~0u-4096 || b.tx_frames<=b.reserved_control_frames ||
           b.tx_frames-b.reserved_control_frames<b.per_peer_frame_limit)
            return std::unexpected(error::invalid_argument);
    }
    return validate(c.peer);
}

enum class disconnect_cause : std::uint8_t { local, remote, timed_out };

struct connected_event {
    peer_id peer;
    address remote;
    bool incoming; // true on the server side
};
struct disconnected_event {
    peer_id peer;
    disconnect_cause cause;
    std::uint32_t reason; // the code passed to disconnect() by whichever side closed
};
struct connect_failed_event {
    peer_id peer;
    error why; // protocol_mismatch, server_full or handshake_timeout
};
struct message_event {
    peer_id peer;
    std::uint8_t channel;
    proto::delivery delivery;
    std::span<const std::byte> bytes; // valid only during the callback
};
using host_event = std::variant<connected_event, disconnected_event, connect_failed_event, message_event>;

struct host_stats {
    std::uint64_t syn_received = 0;
    std::uint64_t cookies_sent = 0;
    std::uint64_t cookies_rejected = 0; // accept with a wrong, altered or expired cookie
    std::uint64_t refusals_sent = 0;
    std::uint64_t accepted = 0;  // incoming connections
    std::uint64_t connected = 0; // outgoing connections completed
    std::uint64_t unknown_tag = 0;
    std::uint64_t migrations = 0;
    std::uint64_t path_probes = 0; // authentic datagrams from an address still being confirmed
    std::uint64_t spoofed = 0; // a known tag from the wrong address, not authenticated there
    std::uint64_t malformed = 0;
    std::uint64_t send_errors = 0;
    std::uint64_t key_failures = 0; // key agreement failed (a public key off the curve)
};

template <datagram_endpoint E, security S = security::none> class host {
    static constexpr bool sealed = S == security::aes128_gcm;
    struct no_identity {};

public:
    static result<host> open(E endpoint, const host_config &config = {}) {
        validate(config)??;
        if (!sealed && (config.server_key || config.identity || config.allow_migration))
            return std::unexpected(error::invalid_argument);
        auto rng = random_stream::seeded()??;
        block128 key;
        fill_random(key)??;
        auto index = hoshino::bounded_map<std::uint32_t,std::uint32_t>::open(config.max_peers)
            ?? [](auto) noexcept { return error::allocation_failed; };
        detail::allocation_status status;
        host h(std::move(endpoint), config, rng, key,status);
        if(status.failed) return std::unexpected(error::allocation_failed);
        h.tags_ = std::move(index);
        h.storage_bytes_=status.bytes+h.tags_.storage_bytes()+sizeof(host)+(h.pool_?sizeof(transport_pool):0);
        if constexpr (sealed) {
            h.identity_ = (config.identity ? ecdh_key::load(*config.identity) : ecdh_key::generate())??;
        }
        return h;
    }

    // The identity clients may pin (host_config::server_key).
    inline const public_key &identity() const noexcept
        requires sealed
    {
        return identity_.public_bytes();
    }

    host(host &&) noexcept = default;
    host &operator=(host &&) noexcept = default;

    // Starts connecting to a server. The connection completes, fails or times out in service().
    inline result<peer_id> connect(const address &server, usec now) noexcept {
        if (active_count() == peers_.size())
            return std::unexpected(error::capacity_exhausted);
        const std::uint32_t s = acquire();
        auto &h = hot_[s];
        h.remote = server;
        h.local_tag = fresh_tag();
        h.remote_tag = 0;
        h.state = slot_state::syn_sent;
        h.incoming = false;
        h.salt = rng_.next();
        h.deadline = now + config_.handshake_timeout;
        h.next_send = now;
        (void)tags_.insert(h.local_tag, s); // fresh_tag() returned a free tag; capacity is max_peers
        ++handshaking_;
        return hot_.at_slot(s);
    }

    inline result<void> send(peer_id id, std::uint8_t channel, proto::delivery d, priority p,
                             std::span<const std::byte> bytes) noexcept {
        const std::uint32_t s = connected_slot(id);
        if (s == none)
            return std::unexpected(error::unknown_peer);
        return engine(s).send(channel, d, p, bytes);
    }
    inline result<void> send_snapshot(peer_id id,std::uint8_t channel,std::span<const std::byte> bytes) noexcept {
        const auto s=connected_slot(id);
        if(s==none) return std::unexpected(error::unknown_peer);
        return engine(s).send(channel,proto::delivery::sequenced,priority::high,bytes,true);
    }
    // Sends to every connected peer; returns how many accepted the message.
    inline std::uint32_t broadcast(std::uint8_t channel, proto::delivery d, priority p,
                                   std::span<const std::byte> bytes) noexcept {
        std::uint32_t n = 0;
        for (auto s : active())
            if (hot_[s].state == slot_state::connected && engine(s).send(channel, d, p, bytes))
                ++n;
        return n;
    }

    // Closes a connection: a connected peer sends a disconnect at the next flush and is reported
    // by the following service(); a connect still in its handshake is abandoned at once.
    inline result<void> disconnect(peer_id id, std::uint32_t reason = 0) noexcept {
        const std::uint32_t s = live_slot(id);
        if (s == none)
            return std::unexpected(error::unknown_peer);
        if (hot_[s].state == slot_state::connected) {
            engine(s).disconnect(reason);
        } else {
            --handshaking_;
            release(s);
        }
        return {};
    }

    // Receives and dispatches datagrams, runs handshake timeouts and reports closed connections.
    // `on_event(const host_event &)` must not throw; message bytes are valid during the call.
    template <class Visitor>
        requires std::is_nothrow_invocable_v<Visitor &, const host_event &>
    [[=sealed ? hoshino::forbid{std::meta::effect_class::blocking, std::meta::effect_class::throws,
                                std::meta::effect_class::unknown} : transport_effects]]
    inline std::size_t service(usec now, Visitor &&on_event) noexcept {
        now_ = now;
        const std::size_t n = io_.receive(
            [&](const datagram_view &v) noexcept { dispatch(v.from, v.bytes, now, on_event); },
            config_.max_receive_per_service);
        if (handshaking_ != 0)
            expire_handshakes(now, on_event);
        reap(on_event);
        return n;
    }

    [[=transport_effects]] inline result<void> flush(usec now) noexcept {
        now_ = now;
        if (handshaking_ != 0)
            for (auto s : active()) {
                auto &h = hot_[s];
                if ((h.state == slot_state::syn_sent || h.state == slot_state::accept_sent) && now >= h.next_send) {
                    h.state == slot_state::syn_sent ? send_syn(s) : send_accept(s);
                    h.next_send = now + config_.handshake_retry;
                }
            }
        for (auto s : active())
            if (hot_[s].state == slot_state::connected)
                (void)engine(s).flush(io_, now);
        return io_.flush();
    }

    inline result<peer_stats> stats(peer_id id) const noexcept {
        const std::uint32_t s = connected_slot(id);
        if (s == none)
            return std::unexpected(error::unknown_peer);
        return engine(s).stats();
    }
    inline result<address> remote(peer_id id) const noexcept {
        const std::uint32_t s = live_slot(id);
        if (s == none)
            return std::unexpected(error::unknown_peer);
        return hot_[s].remote;
    }
    inline bool connected(peer_id id) const noexcept { return connected_slot(id) != none; }
    inline const host_stats &stats() const noexcept { return stats_; }
    inline std::uint32_t connections() const noexcept { return connections_; }
    inline usec now() const noexcept { return now_; } // the time of the last service or flush
    inline E &endpoint() noexcept { return io_; }
    transport_memory_stats memory() const noexcept {
        auto result=pool_?pool_->stats:transport_memory_stats{};
        result.reserved_bytes=result.committed_bytes=storage_bytes_;
        result.active_peers=active_count();
        return result;
    }
    inline const host_config &config() const noexcept { return config_; }

private:
    static constexpr std::uint32_t none = ~0u;
    static constexpr std::uint64_t bucket_us = 4'000'000;

    enum class slot_state : std::uint8_t { free, syn_sent, accept_sent, connected };

    // Hot per-slot metadata: one cache line.
    struct alignas(64) slot {
        address remote{};             // 20
        std::uint32_t local_tag = 0;  // the tag on datagrams we receive
        std::uint32_t remote_tag = 0; // the tag on datagrams we send
        slot_state state = slot_state::free;
        bool incoming = false;
        std::uint32_t engine{};
        std::uint64_t salt = 0;
        usec deadline{0};
        usec next_send{0};
    };
    static_assert(sizeof(slot) == 64 && alignof(slot) == 64);
    struct handshake_state {
        std::uint64_t cookie = 0;
        std::uint32_t bucket = 0;
        session_keys keys{}; // client role, sealed: derived from the cookie, installed on connect
    };

    host(E endpoint, const host_config &c, const random_stream &rng, const block128 &key,
         detail::allocation_status& status)
        : io_(std::move(endpoint)), config_(c),
          peers_(c.engine_budget ? c.engine_budget : c.max_peers,&status), handshake_(c.max_peers,&status),
          engines_(peers_.size(),&status), rng_(rng), cookie_mac_(key) {
        if(status.failed) return;
        if(auto slots=hoshino::slot_pool<slot, peer_id::tag>::open(c.max_peers)) hot_=std::move(*slots);
        else { status.failed=true; return; }
        if (case {auto limits} = c.pool) {
            pool_.reset(new(std::nothrow) transport_pool(limits,c.peer,&status));
            if(!pool_ || status.failed) { status.failed=true; return; }
        }
        for (std::uint32_t i=0; i<peers_.size(); ++i) {
            peer instance(with_trace(c),&status,pool_.get());
            if(status.failed) return;
            peers_[i].emplace(std::move(instance));
            engines_[i]=i;
        }
    }
    // engines_[active_count()..] is the stack of idle peer engines.
    inline std::uint32_t acquire() noexcept {
        const auto engine = engines_[active_count()];
        const auto s = hot_.emplace()->slot;
        hot_[s].engine = engine;
        return s;
    }
    inline std::uint32_t active_count() const noexcept { return std::uint32_t(hot_.size()); }
    inline peer& engine(std::uint32_t s) noexcept { return *peers_[hot_[s].engine]; }
    inline const peer& engine(std::uint32_t s) const noexcept { return *peers_[hot_[s].engine]; }
    inline std::span<const std::uint32_t> active() const noexcept { return hot_.live_slots(); }


    inline std::uint32_t live_slot(peer_id id) const noexcept {
        const auto *h = hot_.get(id);
        return h && h->state != slot_state::free ? id.slot : none;
    }
    inline std::uint32_t connected_slot(peer_id id) const noexcept {
        const std::uint32_t s = live_slot(id);
        return s != none && hot_[s].state == slot_state::connected ? s : none;
    }
    inline std::uint32_t fresh_tag() noexcept {
        for (;;)
            if (const std::uint32_t t = rng_.next_tag(); tags_.find_or(t, detail::no_slot) == detail::no_slot)
                return t;
    }
    inline void release(std::uint32_t s) noexcept {
        auto &h = hot_[s];
        if(pool_ && h.state==slot_state::connected) engine(s).reset();
        tags_.erase(h.local_tag);
        engines_[active_count() - 1] = h.engine;
        (void)hot_.erase(hot_.at_slot(s)); // resets the record to slot{} (free, no tags)
    }


    // CMAC over canonical bytes, written field by field (never an object's bytes).
    inline std::uint64_t cookie(const address &from, std::uint64_t salt, std::uint32_t client_tag,
                                std::uint32_t server_tag, std::uint32_t bucket) const noexcept {
        std::array<std::byte, 64> buf{};
        writer w{buf};
        (void)w.put(static_cast<std::uint8_t>(from.family));
        (void)w.put(from.port);
        (void)w.put(from.ip);
        (void)w.put(salt);
        (void)w.put(client_tag);
        (void)w.put(server_tag);
        (void)w.put(bucket);
        (void)w.put(config_.fingerprint);
        const block128 mac = cookie_mac_(std::span<const std::byte>(buf.data(), w.size()));
        std::uint64_t out;
        std::memcpy(&out, mac.data(), sizeof out);
        return out;
    }

    template <wire_type Body>
    inline void send_control(const address &to, std::uint32_t tag, proto::packet_kind kind, const Body &body) noexcept {
        const auto bytes = std::bit_cast<std::array<std::byte, sizeof(Body)>>(body);
        send_raw(to, tag, kind, bytes);
    }
    inline void send_raw(const address &to, std::uint32_t tag, proto::packet_kind kind,
                         std::span<const std::byte> body) noexcept {
        proto::datagram_header h{tag, 0, {0}, 0, kind, 0, 0};
        if (config_.peer.checksum) {
            h.flags = proto::flag_checksum;
            h.check = datagram_checksum(h, body);
        }
        const auto head = std::bit_cast<std::array<std::byte, sizeof h>>(h);
        if (!io_.send(to, head, body))
            note(stats_.send_errors, trace_kind::io_error);
    }
    inline void refuse(const address &to, std::uint32_t client_tag, std::uint64_t salt, proto::refuse_reason why) noexcept {
        note(stats_.refusals_sent, trace_kind::refused, static_cast<std::uint64_t>(why));
        send_control(to, client_tag, proto::packet_kind::refuse, proto::refuse_body{salt, why, {}});
    }

    inline void send_syn(std::uint32_t s) noexcept {
        const auto &h = hot_[s];
        send_control(h.remote, 0, proto::packet_kind::syn,
                     proto::syn_body{proto::magic, config_.fingerprint, h.salt, h.local_tag, proto::version, S, {}});
    }
    inline void send_accept(std::uint32_t s) noexcept {
        const auto &h = hot_[s];
        const auto &k = handshake_[s];
        send_control(h.remote, 0, proto::packet_kind::accept,
                     proto::accept_body{proto::magic, config_.fingerprint, h.salt, k.cookie, h.local_tag, h.remote_tag,
                                        k.bucket, proto::version, S, {}, own_key()});
    }

    inline void on_syn(const address &from, std::span<const std::byte> body, usec now) noexcept {
        proto::syn_body syn;
        reader r{body};
        // A short syn gets no answer at all: replies must never exceed requests.
        if (!config_.accept_incoming || body.size() < sizeof syn || !r.read(syn) || syn.magic != proto::magic ||
            syn.client_tag == 0) {
            note(stats_.malformed, trace_kind::malformed);
            return;
        }
        ++stats_.syn_received;
        if (syn.version != proto::version || syn.fingerprint != config_.fingerprint || syn.mode != S)
            return refuse(from, syn.client_tag, syn.client_salt, proto::refuse_reason::protocol_mismatch);
        if (active_count() == peers_.size())
            return refuse(from, syn.client_tag, syn.client_salt, proto::refuse_reason::server_full);
        const std::uint32_t server_tag = fresh_tag();
        const auto bucket = static_cast<std::uint32_t>(now.count() / bucket_us);
        ++stats_.cookies_sent;
        send_control(from, syn.client_tag, proto::packet_kind::cookie,
                     proto::cookie_body{syn.client_salt, cookie(from, syn.client_salt, syn.client_tag, server_tag, bucket),
                                        server_tag, bucket, own_key()});
    }

    // The slot a handshake reply addressed to `tag` belongs to, if it is in `state` and came from
    // the server we contacted.
    inline std::uint32_t pending(std::uint32_t tag, const address &from, slot_state state) noexcept {
        const std::uint32_t s = tags_.find_or(tag, detail::no_slot);
        if (s == detail::no_slot || hot_[s].state != state) {
            ++stats_.unknown_tag;
            return none;
        }
        if (hot_[s].remote != from) {
            note(stats_.spoofed, trace_kind::spoofed);
            return none;
        }
        return s;
    }

    template <class Visitor>
    inline void on_cookie(const address &from, std::uint32_t tag, std::span<const std::byte> body, Visitor &on_event) noexcept {
        proto::cookie_body c;
        reader r{body};
        if (!r.read(c) || c.server_tag == 0) {
            note(stats_.malformed, trace_kind::malformed);
            return;
        }
        const std::uint32_t s = pending(tag, from, slot_state::syn_sent);
        if (s == none || hot_[s].salt != c.client_salt)
            return;
        auto &h = hot_[s];
        handshake_[s] = {c.cookie, c.bucket, {}};
        if constexpr (sealed) {
            const auto fail = [&](error why) {
                const peer_id id = hot_.at_slot(s);
                --handshaking_;
                release(s);
                report(on_event, host_event{connect_failed_event{id, why}});
            };
            if (case {auto &key} = config_.server_key && key != c.server_key)
                return fail(error::untrusted_server);
            std::pair<block128, block128> keys;
            match (derive(c.server_key, h.salt, h.local_tag, c.server_tag, identity_.public_bytes(), c.server_key, keys)) {
                case {.value} => {}
                case {.error: error why} => {
                    note(stats_.key_failures, trace_kind::key_failure);
                    return fail(why);
                }
            };
            handshake_[s].keys = {keys.first, keys.second}; // client: sends c2s, receives s2c
        }
        h.remote_tag = c.server_tag;
        h.state = slot_state::accept_sent;
        send_accept(s);
        h.next_send = now_ + config_.handshake_retry;
    }

    template <class Visitor>
    inline void on_accept(const address &from, std::span<const std::byte> body, usec now, Visitor &on_event) noexcept {
        proto::accept_body a;
        reader r{body};
        if (!config_.accept_incoming || !r.read(a) || a.magic != proto::magic || a.client_tag == 0 ||
            a.server_tag == 0) {
            note(stats_.malformed, trace_kind::malformed);
            return;
        }
        const auto current = static_cast<std::uint32_t>(now.count() / bucket_us);
        const bool fresh = a.bucket == current || a.bucket + 1u == current;
        if (a.version != proto::version || a.fingerprint != config_.fingerprint || a.mode != S || !fresh ||
            a.cookie != cookie(from, a.client_salt, a.client_tag, a.server_tag, a.bucket)) {
            note(stats_.cookies_rejected, trace_kind::cookie_rejected);
            return;
        }
        // The cookie proves the client received our reply at `from`; only now is state created.
        if (const std::uint32_t existing = tags_.find_or(a.server_tag, detail::no_slot); existing != detail::no_slot) {
            const auto &e = hot_[existing];
            if (e.state == slot_state::connected && e.incoming && e.remote == from && e.remote_tag == a.client_tag)
                engine(existing).send_control_now(io_, proto::packet_kind::ack, now); // our confirmation was lost
            else
                refuse(from, a.client_tag, a.client_salt, proto::refuse_reason::retry);
            return;
        }
        if (active_count() == peers_.size())
            return refuse(from, a.client_tag, a.client_salt, proto::refuse_reason::server_full);
        session_keys keys{};
        if constexpr (sealed) {
            std::pair<block128, block128> k;
            if (!derive(a.client_key, a.client_salt, a.client_tag, a.server_tag, a.client_key, identity_.public_bytes(), k)) {
                note(stats_.key_failures, trace_kind::key_failure);
                return;
            }
            keys = {k.second, k.first}; // server: sends s2c, receives c2s
        }
        const std::uint32_t s = acquire();
        auto &h = hot_[s];
        h.remote = from;
        h.local_tag = a.server_tag;
        h.remote_tag = a.client_tag;
        h.state = slot_state::connected;
        h.incoming = true;
        (void)tags_.insert(a.server_tag, s); // checked free above; capacity is max_peers
        engine(s).open(from, a.client_tag, now);
        engine(s).identify(hot_.at_slot(s));
        if constexpr (sealed)
            engine(s).secure(keys);
        ++connections_;
        ++stats_.accepted;
        // Confirms at once (sealed when encrypted: the client's key confirmation), so the client
        // completes in 1.5 round trips even with nothing to send.
        engine(s).send_control_now(io_, proto::packet_kind::ack, now);
        report(on_event, host_event{connected_event{hot_.at_slot(s), from, true}});
    }

    template <class Visitor>
    inline void on_refuse(const address &from, std::uint32_t tag, std::span<const std::byte> body, Visitor &on_event) noexcept {
        proto::refuse_body f;
        reader r{body};
        if (!r.read(f)) {
            note(stats_.malformed, trace_kind::malformed);
            return;
        }
        std::uint32_t s = tags_.find_or(tag, detail::no_slot);
        if (s == detail::no_slot ||
            (hot_[s].state != slot_state::syn_sent && hot_[s].state != slot_state::accept_sent) ||
            hot_[s].remote != from || hot_[s].salt != f.client_salt)
            return;
        auto &h = hot_[s];
        if (f.reason == proto::refuse_reason::retry) {
            h.state = slot_state::syn_sent; // a new syn draws a new server tag
            h.next_send = now_;
            return;
        }
        const error why = f.reason == proto::refuse_reason::server_full ? error::server_full : error::protocol_mismatch;
        const peer_id id = hot_.at_slot(s);
        --handshaking_;
        release(s);
        report(on_event, host_event{connect_failed_event{id, why}});
    }

    template <class Visitor> inline void expire_handshakes(usec now, Visitor &on_event) noexcept {
        for (auto i=active_count(); i; ) {
            auto s=active()[--i];
            auto &h = hot_[s];
            if ((h.state == slot_state::syn_sent || h.state == slot_state::accept_sent) && now >= h.deadline) {
                const peer_id id = hot_.at_slot(s);
                --handshaking_;
                release(s);
                report(on_event, host_event{connect_failed_event{id, error::handshake_timeout}});
            }
        }
    }

    // Reports and frees connections their peer engine has closed.
    template <class Visitor> inline void reap(Visitor &on_event) noexcept {
        for (auto i=active_count(); i; ) {
            auto s=active()[--i];
            if (hot_[s].state != slot_state::connected)
                continue;
            const auto &p = engine(s);
            const peer_state st = p.state();
            if (st == peer_state::connected)
                continue;
            const peer_id id = hot_.at_slot(s);
            const disconnected_event e{id,
                                       st == peer_state::timed_out ? disconnect_cause::timed_out
                                       : p.remote_closed()          ? disconnect_cause::remote
                                                                    : disconnect_cause::local,
                                       p.remote_closed() ? p.remote_reason() : p.local_reason()};
            --connections_;
            release(s);
            report(on_event, host_event{e});
        }
    }

    inline std::array<std::byte, 64> own_key() const noexcept {
        if constexpr (sealed)
            return identity_.public_bytes();
        else
            return {};
    }

    // The (c2s, s2c) keys of a connection: AES-CMAC over the ECDH shared secret.
    inline result<void> derive(const public_key &remote, std::uint64_t salt, std::uint32_t client_tag, std::uint32_t server_tag,
                               const public_key &client_key, const public_key &server_key,
                               std::pair<block128, block128> &out) const noexcept
        requires sealed
    {
        const shared_secret shared = identity_.agree(remote)??;
        std::array<std::byte, 16> salt_bytes;
        std::memcpy(salt_bytes.data(), &salt, 8);
        std::memcpy(salt_bytes.data() + 8, &client_tag, 4);
        std::memcpy(salt_bytes.data() + 12, &server_tag, 4);
        out = derive_session_keys(salt_bytes, shared, client_key, server_key);
        return {};
    }


    template <class Visitor>
    inline void dispatch(const address &from, std::span<const std::byte> bytes, usec now, Visitor &on_event) noexcept {
        reader r{bytes};
        proto::datagram_header h;
        if (!r.read(h)) {
            note(stats_.malformed, trace_kind::malformed);
            return;
        }
        const auto body = r.rest();
        if (!checksum_ok(h, body)) {
            note(stats_.malformed, trace_kind::malformed);
            return;
        }
        switch (h.kind) {
        case proto::packet_kind::syn:
            return on_syn(from, body, now);
        case proto::packet_kind::cookie:
            return on_cookie(from, h.conn_tag, body, on_event);
        case proto::packet_kind::accept:
            return on_accept(from, body, now, on_event);
        case proto::packet_kind::refuse:
            return on_refuse(from, h.conn_tag, body, on_event);
        default:
            break;
        }
        const std::uint32_t s = tags_.find_or(h.conn_tag, detail::no_slot);
        if (s == detail::no_slot) {
            ++stats_.unknown_tag;
            return;
        }
        auto &sl = hot_[s];
        if (sl.remote != from) {
            if constexpr(sealed) {
                if(config_.allow_migration && sl.state==slot_state::connected) {
                    using check=typename std::remove_cvref_t<decltype(engine(s))>::path_check;
                    switch(engine(s).validate_path(io_,from,h,body,now,rng_)) {
                    case check::migrated:sl.remote=from;++stats_.migrations;return;
                    case check::probing:++stats_.path_probes;return;
                    case check::rejected:break;
                    }
                }
            }
            note(stats_.spoofed, trace_kind::spoofed);
            return;
        }
        if (sl.state == slot_state::accept_sent) {
            // The server's first authentic datagram completes our handshake.
            engine(s).open(sl.remote, sl.remote_tag, now);
            engine(s).identify(hot_.at_slot(s));
            if constexpr (sealed)
                engine(s).secure(handshake_[s].keys);
            if (!engine(s).authenticate(h, body))
                return;
            sl.state = slot_state::connected;
            --handshaking_;
            ++connections_;
            ++stats_.connected;
            report(on_event, host_event{connected_event{hot_.at_slot(s), sl.remote, false}});
        }
        if (sl.state != slot_state::connected)
            return;
        const peer_id id = hot_.at_slot(s);
        engine(s).receive(h, body, now, [&](std::uint8_t channel, proto::delivery d, std::span<const std::byte> m) noexcept {
            on_event(host_event{message_event{id, channel, d, m}});
        });
    }

    E io_;
    host_config config_;
    std::unique_ptr<transport_pool> pool_;
    std::size_t storage_bytes_{};

    static inline peer_config with_trace(const host_config &c) noexcept {
        peer_config p = c.peer;
        if (c.trace)
            p.trace = c.trace;
        return p;
    }
    inline void note(std::uint64_t &counter, trace_kind kind, std::uint64_t value = 0, peer_id peer = {}) noexcept {
        ++counter;
        config_.trace.on_trace(trace_event{kind, peer, value});
    }
    // Traces a connection event, then hands it to the visitor.
    template <class Visitor> inline void report(Visitor &on_event, const host_event &e) noexcept {
        if (config_.trace)
            match (e) {
                case {connected_event: const auto &c} => {
                    config_.trace.on_trace(trace_event{trace_kind::connected, c.peer, c.incoming ? 1u : 0u});
                }
                case {disconnected_event: const auto &d} if (d.cause == disconnect_cause::timed_out) => {
                    config_.trace.on_trace(trace_event{trace_kind::timed_out, d.peer, 0});
                }
                case {disconnected_event: const auto &d} => {
                    config_.trace.on_trace(trace_event{trace_kind::disconnected, d.peer, d.reason});
                }
                case {connect_failed_event: const auto &f} => {
                    config_.trace.on_trace(trace_event{trace_kind::connect_failed, f.peer, static_cast<std::uint64_t>(f.why)});
                }
                case {message_event: _} => {} // messages are counted in stats, not traced
            };
        on_event(e);
    }
    hoshino::slot_pool<slot, peer_id::tag> hot_;
    detail::fixed_array<std::optional<peer>> peers_;
    detail::fixed_array<handshake_state> handshake_;
    detail::fixed_array<std::uint32_t> engines_;
    hoshino::bounded_map<std::uint32_t, std::uint32_t> tags_; // connection tag -> slot
    random_stream rng_;
    cmac128 cookie_mac_;
    std::uint32_t handshaking_ = 0, connections_ = 0;
    usec now_{0};
    host_stats stats_{};
    [[no_unique_address]] std::conditional_t<sealed, ecdh_key, no_identity> identity_{};
};
}
