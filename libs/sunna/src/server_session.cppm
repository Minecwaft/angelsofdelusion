export module sunna:server_session;
import std;
import hoshino;
import :api;
import :wire;
import :peer;
import :host;
import :trace;
import :replication;

export namespace sunna {
template <class Server> class local_player;

// The authoritative side: owns the state and steps it every tick_length. A dedicated server runs it
// alone; Host & Play adds attach_local_player(). The host must outlive the session.
template <game G, class Host> class server_session {
public:
    using state_type = typename G::state;
    using input_type = typename G::input;
    using layout = replicated_layout<state_type>;
    static constexpr std::size_t state_bytes = layout::bytes;

    consteval { detail::check_game(^^G, ^^input_type); }

    // The session keeps the current and previous images on the heap, copied in place from
    // `initial`. For an image too large for the caller's stack, use open_with.
    template<std::uint64_t Base=protocol_fingerprint> static result<server_session> open(Host &host, const session_config &config = {}) {
        return open_with<Base>(host, config, [](state_type &) noexcept -> result<void> { return {}; });
    }
    template<std::uint64_t Base=protocol_fingerprint> static result<server_session> open(Host &host, const session_config &config, const state_type &initial) {
        return open_with<Base>(host, config, [&](state_type &s) noexcept -> result<void> { s = initial; return {}; });
    }
    // `fill(state)` writes the initial image into the session's own value-initialized storage
    // (for example reisa's replicated_game::bind_into), so no image passes through the stack.
    template<std::uint64_t Base=protocol_fingerprint, class Fill>
        requires std::is_nothrow_invocable_r_v<result<void>, Fill &, state_type &>
    static result<server_session> open_with(Host &host, const session_config &config, Fill &&fill) {
        const auto budget = check_budget<G>(config, host.config().peer, true)??;
        if constexpr(requires{host.config().pool;}) {
            if(host.config().pool && plan_frames(proto::delivery::reliable_unordered,budget.snapshot_bytes).count>
                    host.config().pool->per_peer_frame_limit)
                return std::unexpected(error::capacity_exhausted);
        }
        if(host.config().fingerprint!=session_fingerprint<G>(Base)) return std::unexpected(error::protocol_mismatch);
        server_session out(host, config, budget.snapshot_bytes);
        if(out.held_status_.failed) return std::unexpected(error::allocation_failed);
        fill(out.held_.current())??;
        out.held_.previous() = out.held_.current();
        // Tick 0 is the initial state, a valid baseline like any other.
        layout::save(out.held_.current(), out.flat_.window(0, state_bytes));
        out.flat_ticks_[0] = 0;
        return out;
    }

    server_session(server_session &&) noexcept = default;
    server_session &operator=(server_session &&) noexcept = default;

    template <class Visitor> inline std::size_t update(usec now, Visitor &&on_event) noexcept {
        return update_with_inputs(now,on_event,[&](unsigned slot,tick,usec) noexcept { return last_input_[slot]; });
    }
    template<class Visitor,class Lookup>
    inline std::size_t update_with_inputs(usec now,Visitor&& on_event,Lookup&& local_at) noexcept {
        static_assert(std::is_nothrow_invocable_r_v<input_type,Lookup&,unsigned,tick,usec>);
        if (!status_) return 0;
        Host &host = host_.get();
        host.service(now, [&](const host_event &e) noexcept { on_host_event(e, on_event); });
        if (!started_) {
            started_ = true;
            clock_.start(now, config_.interval(tick_));
        }
        const std::size_t ran = clock_.run(now, config_.max_catch_up, [&](usec at) noexcept {
            for(unsigned i=0;i<config_.max_players;++i)
                if(players_[i].local) last_input_[i]=local_at(i,tick_+1,at);
            status_ = step_once();
            return status_.has_value();
        }, [&] noexcept { return config_.interval(tick_); });
        if (!status_) return ran;
        clock_.settle(now, config_.interval(tick_), config_.retain_debt); // behind by more than max_catch_up
        (void)host.flush(now);
        return ran;
    }

    result<void> admit(peer_id id,unsigned slot) noexcept {
        if(!config_.manual_admission || slot>=config_.max_players || players_[slot].present ||
           !host_.get().connected(id) || slot_of(id)!=none) return std::unexpected(error::invalid_argument);
        players_[slot]=player{.peer=id,.newest_input=tick_,.present=true};
        last_input_[slot]={};
        std::ranges::fill(input_ticks_.window(std::size_t{slot}*config_.history,config_.history),detail::no_tick);
        return {};
    }
    // A player slot for the process's own player (Host & Play). error::server_full without one.
    inline result<local_player<server_session>> attach_local_player() noexcept {
        const auto s = free_slot();
        if (s == none)
            return std::unexpected(error::server_full);
        players_[s] = player{.present = true, .local = true};
        last_input_[s] = input_type{};
        return local_player<server_session>(*this, static_cast<std::uint8_t>(s));
    }
    inline void detach_local_player(std::uint8_t slot) noexcept pre(slot < config_.max_players) {
        if (players_[slot].local)
            players_[slot] = player{};
    }

    // The authoritative state. Server-side game logic may change it between updates (spawning a
    // joining player, say); clients receive the change with the next snapshot.
    // A mutable reference can escape, so future steps must revalidate the image.
    inline state_type &state() noexcept { exposed_=true; return held_.current(); }
    // Borrow only during the callback. Do not retain references to the image.
    template<class Edit> void edit_state(Edit edit) noexcept {
        static_assert(std::is_nothrow_invocable_r_v<void,Edit&,state_type&>);
        edited_=true;
        edit(held_.current());
    }
    inline const state_type &state() const noexcept { return held_.current(); }
    inline const state_type &previous() const noexcept { return held_.previous(); }
    inline tick current_tick() const noexcept { return tick_; }
    inline float alpha(usec now) const noexcept { return detail::interpolation(now, clock_.last_at, config_.interval(tick_)); }
    // state_hash128 of the replicated bytes after `t`, while `t` is in the history window.
    inline result<hash128> hash_at(tick t) const noexcept {
        if (!held(t))
            return std::unexpected(error::invalid_argument);
        const auto offset = (t % config_.history) * state_bytes;
        return state_hash128({flat_.data() + offset, state_bytes});
    }
    // The input each slot used at tick `t`, while `t` is in the history window.
    inline result<std::span<const input_type>> inputs_at(tick t) noexcept {
        if (!held(t))
            return std::unexpected(error::invalid_argument);
        return std::span<const input_type>(applied_.window(std::size_t{t % config_.history} * config_.max_players,
                                                           config_.max_players));
    }
    inline const step_status<G> &status() const noexcept { return status_; }
    inline const session_stats &stats() const noexcept { return stats_; }
    inline const session_config &config() const noexcept { return config_; }
    inline std::uint32_t players() const noexcept {
        std::uint32_t n = 0;
        for (const auto &p : players_)
            n += p.present;
        return n;
    }

private:
    friend class local_player<server_session>;
    static constexpr std::uint32_t none = ~0u;

    struct player {
        peer_id peer{};
        tick newest_input = 0;
        tick acked = detail::no_tick;
        tick syncing = detail::no_tick;
        bool present = false, local = false;
    };

    server_session(Host &host, const session_config &config, std::size_t snapshot_max)
        : host_(host), config_(config), held_(&held_status_),
          players_(config.max_players, &held_status_),
          last_input_(config.max_players, &held_status_),
          step_inputs_(config.max_players, &held_status_),
          inputs_(std::size_t{config.max_players} * config.history, &held_status_),
          input_ticks_(std::size_t{config.max_players} * config.history, &held_status_, detail::unset_tick),
          flat_(std::size_t{config.history} * state_bytes, &held_status_),
          flat_ticks_(config.history, &held_status_, detail::unset_tick),
          applied_(std::size_t{config.max_players} * config.history, &held_status_),
          zero_(state_bytes, &held_status_, detail::zero_byte),
          scratch_(snapshot_max, &held_status_) {}

    inline bool held(tick t) const noexcept {
        return t <= tick_ && tick_ - t < config_.history && flat_ticks_[t % config_.history] == t;
    }

    inline std::uint32_t free_slot() const noexcept {
        for (std::uint32_t s = 0; s < config_.max_players; ++s)
            if (!players_[s].present)
                return s;
        return none;
    }
    inline std::uint32_t slot_of(peer_id peer) const noexcept {
        for (std::uint32_t s = 0; s < config_.max_players; ++s)
            if (players_[s].present && !players_[s].local && players_[s].peer == peer)
                return s;
        return none;
    }

    template <class Visitor> inline void on_host_event(const host_event &e, Visitor &on_event) noexcept {
        match (e) {
            case {connected_event: const auto &c} => {
                if (!c.incoming || config_.manual_admission) {
                    on_event(e);
                    return;
                }
                const auto s = free_slot();
                if (s == none) {
                    ++stats_.refused_players;
                    config_.trace.on_trace(trace_event{trace_kind::player_refused, c.peer, 0});
                    (void)host_.get().disconnect(c.peer, session_full_reason);
                    return;
                }
                players_[s] = player{.peer = c.peer, .newest_input = tick_, .present = true};
                last_input_[s] = input_type{};
                // Future packets from the previous occupant must not survive a reconnect.
                std::ranges::fill(input_ticks_.window(std::size_t{s}*config_.history,config_.history),detail::no_tick);
                config_.trace.on_trace(trace_event{trace_kind::player_joined, c.peer, s});
                on_event(player_joined{c.peer, static_cast<std::uint8_t>(s)});
            }
            case {disconnected_event: const auto &d} => {
                const auto s = slot_of(d.peer);
                if (s == none) {
                    on_event(e);
                    return;
                }
                players_[s] = player{};
                config_.trace.on_trace(trace_event{trace_kind::player_left, d.peer, s});
                on_event(player_left{d.peer, static_cast<std::uint8_t>(s)});
            }
            case {message_event: const auto &m} => {
                const auto s = m.channel == config_.input_channel ? slot_of(m.peer) : none;
                if (s == none) {
                    on_event(e);
                    return;
                }
                on_input(s, m.bytes);
            }
            case {connect_failed_event: const auto &f} => {
                (void)f;
                on_event(e);
            }
        };
    }

    inline void on_input(std::uint32_t s, std::span<const std::byte> bytes) noexcept {
        detail::input_header h;
        if (bytes.size() < sizeof h) {
            ++stats_.malformed;
            return;
        }
        std::memcpy(&h, bytes.data(), sizeof h);
        if (h.count == 0 || h.count > config_.history || h.newest < h.count-1) {
            ++stats_.malformed;
            return;
        }
        // Every future tick in the window has a distinct slot. Stage only in
        // holes and publish their tags after validating the complete batch.
        auto payload=bytes.subspan(sizeof h);
        const tick first=h.newest-(h.count-1);
        const auto slot=std::size_t{s}*config_.history;
        auto index=[&](tick t) { return slot+t%config_.history; };
        auto pending=[&](tick t) { return t>tick_ && t-tick_<config_.history; };
        for(unsigned i=0;i<h.count;++i) {
            input_type in{};
            if(!read_input<G>(payload,in)) {++stats_.malformed;return;}
            const tick t=first+i;
            if(pending(t) && input_ticks_[index(t)]!=t) inputs_[index(t)]=in;
        }
        if(!payload.empty()) {++stats_.malformed;return;}
        for(unsigned i=0;i<h.count;++i) {
            const tick t=first+i;
            if(pending(t)) input_ticks_[index(t)]=t;
        }
        ++stats_.inputs_received;
        auto &p = players_[s];
        // Losing a baseline requires a fresh full image even if one was already acknowledged.
        if(h.newest>=p.newest_input && h.acked==detail::no_tick && p.acked!=detail::no_tick) {
            p.acked=detail::no_tick;
            p.syncing=detail::no_tick;
        }
        if(h.acked!=detail::no_tick && h.acked<=tick_ && (p.acked==detail::no_tick || h.acked>p.acked)) {
            p.acked=h.acked;
            if(p.syncing!=detail::no_tick && h.acked>=p.syncing) p.syncing=detail::no_tick;
        }
        if (h.newest <= tick_)
            ++stats_.inputs_late;
        p.newest_input = std::max(p.newest_input, h.newest);
    }

    // A game can invalidate its prior delta chain when the stage changes.
    // An acknowledgement still in flight cannot reopen an older generation.
    tick baseline_floor_{};
    unsigned generation_{};
    [[=hoshino::hot]] inline step_status<G> step_once() noexcept {
        const tick t = tick_ + 1;
        for (std::uint32_t s = 0; s < config_.max_players; ++s) {
            const auto &p = players_[s];
            if (!p.present) {
                step_inputs_[s] = input_type{};
                continue;
            }
            const std::size_t k = std::size_t{s} * config_.history + t % config_.history;
            if (!p.local && input_ticks_[k] == t)
                last_input_[s] = inputs_[k];
            else if (!p.local)
                ++stats_.inputs_missing;
            step_inputs_[s] = last_input_[s];
            last_input_[s] = continued_input<G>(step_inputs_[s]);
        }
        observe(host_.get(),session_phase::simulation,true);
        if constexpr (std::is_void_v<step_result<G>>) {
            held_.previous() = held_.current();
            G::step(held_.current(), step_inputs_, t);
        } else if constexpr(requires { { G::forward(held_.current(),step_inputs_,t) } noexcept -> std::same_as<step_result<G>>; }) {
            std::meta::effects::require(^^G::forward,detail::impure,"resident authority step must be pure: ");
            if(!tick_ || exposed_ || edited_) {
                held_.spare(0)=held_.current();
                run_step<G>(held_.spare(0),step_inputs_,t)??;
                held_.advance(0);
                edited_=false;
            } else {
                held_.previous()=held_.current();
                G::forward(held_.current(),step_inputs_,t)??;
            }
        } else {
            held_.spare(0) = held_.current();
            run_step<G>(held_.spare(0), step_inputs_, t)??;
            held_.advance(0); // the stepped image becomes current without another copy
        }
        observe(host_.get(),session_phase::simulation,false);
        if constexpr(requires {G::baseline(held_.current());}) {
            if(G::baseline(held_.current())!=generation_) {
                generation_=G::baseline(held_.current());
                baseline_floor_=t;
                for(auto &p:players_) p.syncing=detail::no_tick;
            }
        }
        tick_ = t;
        ++stats_.ticks;
        const std::size_t h = t % config_.history;
        auto flat = flat_.window(h * state_bytes, state_bytes);
        layout::save(held_.current(), flat);
        flat_ticks_[h] = t;

        std::memcpy(applied_.data() + h * config_.max_players, step_inputs_.data(),
                    std::size_t{config_.max_players} * sizeof(input_type));
        if (t % config_.snapshot_interval == 0) {
            bool computed = false;
            for (std::uint32_t s = 0; s < config_.max_players; ++s)
                if (players_[s].present && !players_[s].local) {
                    if constexpr (verify_snapshots<G>) if (!computed) {
                        outgoing_digest_ = state_hash128(flat);
                        ++stats_.state_hash_calls;
                        stats_.state_hash_bytes += state_bytes;
                        computed = true;
                    }
                    send_snapshot(s);
                }
        }
        return {};
    }

    inline void send_snapshot(std::uint32_t s) noexcept {
        auto &p = players_[s];
        const std::size_t h = tick_ % config_.history;
        bool usable = p.acked != detail::no_tick && held(p.acked) && p.acked>=baseline_floor_;
        // Reliable transport retries individual fragments. Avoid queueing a full
        // copy per tick while awaiting the first application-level acknowledgement.
        if(!usable && p.syncing!=detail::no_tick && held(p.syncing)) return;
        const std::span<const std::byte> baseline =
            usable ? flat_.window(std::size_t{p.acked % config_.history} * state_bytes, state_bytes)
                   : std::span<const std::byte>(zero_.data(), state_bytes);
        std::size_t inputs_bytes=0;
        if constexpr(shares_inputs<G>) {
            for(unsigned i=0;i<config_.max_players;++i) {
                const auto& in=applied_[h*config_.max_players+i];
                auto prior=tick_>1?&applied_[((tick_-1)%config_.history)*config_.max_players+i]:nullptr;
                auto bytes=encoded_size<G>(in,prior);
                if(!bytes || bytes>sizeof(in)) {++stats_.send_errors;return;}
                write_input<G>(scratch_.window(sizeof(detail::snapshot_header)+inputs_bytes,bytes),in,prior);
                inputs_bytes+=bytes;
            }
        }
        // Shared clients project disclosed inputs to continuation state
        // before prediction. Apply that same projection on the wire when
        // a burst would fragment the snapshot. Applied history is immutable.
        if constexpr(shares_inputs<G> && tagged_input<G>) {
            constexpr auto overhead=sizeof(detail::snapshot_header)+hoshino::delta::sparse_bound(state_bytes)
                +(verify_snapshots<G>?sizeof(hash128):0);
            if(overhead+inputs_bytes>input_message_limit) {
                inputs_bytes=0;
                for(unsigned i=0;i<config_.max_players;++i) {
                    auto in=continued_input<G>(applied_[h*config_.max_players+i]);
                    auto bytes=encoded_size<G>(in);
                    if(!bytes || bytes>sizeof(in)) {++stats_.send_errors;return;}
                    write_input<G>(scratch_.window(sizeof(detail::snapshot_header)+inputs_bytes,bytes),in);
                    inputs_bytes+=bytes;
                }
            }
        }
        const std::size_t head = sizeof(detail::snapshot_header) + inputs_bytes;
        std::size_t n = 0;
        match (hoshino::delta::sparse_encode(baseline, flat_.window(h * state_bytes, state_bytes), scratch_.window(head, scratch_.size() - head))) {
            case {.value: std::size_t bytes} => { n = bytes; }
            case {.error: _} => { // unreachable: scratch_ holds hoshino::delta::sparse_bound(state_bytes)
                ++stats_.send_errors;
                return;
            }
        };
        // A fragmented correction can outlive the original baseline. Send
        // an independent image and keep only one reliable image outstanding.
        constexpr std::size_t trailer=verify_snapshots<G> ? sizeof(hash128) : 0;
        if(usable && head+n+trailer>input_message_limit) {
            if(p.syncing!=detail::no_tick && held(p.syncing)) return;
            auto full=hoshino::delta::sparse_encode(std::span<const std::byte>(zero_.data(),state_bytes),
                                   flat_.window(h*state_bytes,state_bytes),scratch_.window(head,scratch_.size()-head));
            if(!full) {++stats_.send_errors;return;}
            n=*full;
            usable=false;
        }
        const detail::snapshot_header header{
            .tick = tick_,
            .baseline = usable ? p.acked : detail::no_tick,
            .newest_input = p.newest_input,
            .lead = static_cast<std::int32_t>(p.newest_input - tick_),
            .delta_bytes = static_cast<std::uint32_t>(n),
            .slot = static_cast<std::uint8_t>(s),
            .players = config_.max_players,
            .disclosure = std::uint16_t(G::disclosure),
        };
        std::memcpy(scratch_.data(), &header, sizeof header);
        if constexpr (verify_snapshots<G>) {
            std::memcpy(scratch_.data() + head + n, &outgoing_digest_, sizeof(hash128));
            n += sizeof(hash128);
        }
        auto snapshot=std::span<const std::byte>(scratch_.data(),head+n);
        const auto sent=[&]() noexcept {
            if(!usable) return host_.get().send(p.peer,config_.snapshot_channel,
                proto::delivery::reliable_unordered,priority::high,snapshot);
            if constexpr(requires {host_.get().send_snapshot(p.peer,config_.snapshot_channel,snapshot);})
                return host_.get().send_snapshot(p.peer,config_.snapshot_channel,snapshot);
            else return host_.get().send(p.peer,config_.snapshot_channel,proto::delivery::sequenced,priority::high,snapshot);
        }();
        if (!sent) {
            ++stats_.send_errors;
            return;
        }
        if(!usable) p.syncing=tick_;
        ++stats_.snapshots_sent;
        stats_.full_snapshots += !usable;
        stats_.snapshot_bytes += head + n;
    }


    std::reference_wrapper<Host> host_;
    session_config config_;
    detail::allocation_status held_status_{};
    detail::image_ring<state_type, std::is_void_v<step_result<G>> ? 2u : 3u> held_;
    bool exposed_{},edited_{};
    tick tick_ = 0;
    bool started_ = false;
    tick_clock clock_{};
    detail::fixed_array<player> players_;
    detail::fixed_array<input_type> last_input_, step_inputs_;
    detail::fixed_array<input_type> inputs_; // [slot][tick % history]
    detail::fixed_array<tick> input_ticks_;
    detail::fixed_array<std::byte> flat_; // [tick % history][state_bytes]
    detail::fixed_array<tick> flat_ticks_;
    hash128 outgoing_digest_{};
    detail::fixed_array<input_type> applied_; // [tick % history][slot]
    detail::fixed_array<std::byte> zero_, scratch_;
    step_status<G> status_{};
    session_stats stats_{};
};

// Host & Play's own player: the same game-facing surface as client_session, reading the
// authoritative state directly. Holds a reference to the server, which must outlive it.
template <class Server> class local_player {
public:
    using state_type = typename Server::state_type;
    using input_type = typename Server::input_type;

    inline std::uint8_t slot() const noexcept { return slot_; }
    inline bool ready() const noexcept { return server_.get().status().has_value(); }
    inline void submit(const input_type &in) noexcept { server_.get().last_input_[slot_] = in; }
    inline const state_type &current() const noexcept { return std::as_const(server_.get()).state(); }
    inline const state_type &previous() const noexcept { return server_.get().previous(); }
    inline tick current_tick() const noexcept { return server_.get().current_tick(); }
    inline float alpha(usec now) const noexcept { return server_.get().alpha(now); }

private:
    friend Server;
    inline local_player(Server &server, std::uint8_t slot) noexcept : server_(server), slot_(slot) {}
    std::reference_wrapper<Server> server_;
    std::uint8_t slot_;
};
}
