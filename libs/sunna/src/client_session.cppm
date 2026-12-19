export module sunna:client_session;
import std;
import hoshino;
import :api;
import :wire;
import :peer;
import :host;
import :trace;
import :replication;

export namespace sunna {
// Transfer the prediction clock with the published images. Worker wake-up
// times include scheduling jitter and cannot define a tick boundary.
struct presentation_interval {
    usec last{}, next{};
    constexpr float alpha(usec now) const noexcept {
        return next > last ? detail::interpolation(now,last,next-last) : 1.f;
    }
};

// A remote player: predicts its own inputs ahead of the server and reconciles on every snapshot.
// `server` is the host connection to the server (connected or still connecting).
template <game G, class Host, class Replay = std::monostate> class client_session {
public:
    using state_type = typename G::state;
    using input_type = typename G::input;
    using layout = replicated_layout<state_type>;
    static constexpr std::size_t state_bytes = layout::bytes;

    consteval {
        detail::check_game(^^G, ^^input_type);
        if constexpr(!shares_inputs<G>) {
            static_assert(std::same_as<Replay,std::monostate>);
            static_assert(requires(state_type& s,const input_type& i,unsigned slot,tick t) {
                { G::predict(s,i,slot,t) } noexcept -> std::same_as<step_result<G>>;
            }, "owner-only sessions require predict(state, input, slot, tick)");
            std::meta::effects::require(^^G::predict,detail::impure,"owner prediction must be pure: ");
        }
        // A zero-replay correction bypasses step. Check that entry independently.
        if constexpr (requires(state_type &s, tick t) { G::restore(s, t); }) {
            static_assert(requires(state_type &s, tick t) {
                { G::restore(s, t) } noexcept -> std::same_as<step_status<G>>;
            }, "sunna::game: restore must be noexcept and return the session step status");
            std::meta::effects::require(^^G::restore, detail::impure, "sunna::game: restore must be pure: ");
        }
    }

    // As for server_session: images live on the heap; open_with fills them in place.
    template<std::uint64_t Base=protocol_fingerprint> static result<client_session> open(Host &host, peer_id server, const session_config &config = {}) {
        return open_with<Base>(host, server, config, [](state_type &) noexcept -> result<void> { return {}; });
    }
    template<std::uint64_t Base=protocol_fingerprint> static result<client_session> open(Host &host, peer_id server, const session_config &config,
                                       const state_type &initial, Replay replay = {}) {
        return open_with<Base>(host, server, config, [&](state_type &s) noexcept -> result<void> { s = initial; return {}; },
                               std::move(replay));
    }
    template<std::uint64_t Base=protocol_fingerprint, class Fill>
        requires std::is_nothrow_invocable_r_v<result<void>, Fill &, state_type &>
    static result<client_session> open_with(Host &host, peer_id server, const session_config &config, Fill &&fill,
                                            Replay replay = {}) {
        check_budget<G>(config, host.config().peer, false)??;
        if(host.config().fingerprint!=session_fingerprint<G>(Base)) return std::unexpected(error::protocol_mismatch);
        client_session out(host, server, config, std::move(replay));
        if(out.held_status_.failed) return std::unexpected(error::allocation_failed);
        fill(out.held_.current())??;
        out.held_.previous() = out.held_.current();
        return out;
    }

    client_session(client_session &&) noexcept = default;
    client_session &operator=(client_session &&) noexcept = default;

    inline void submit(const input_type &in) noexcept { latched_ = in; }

    // Services the host, applies the newest snapshot, predicts every tick that is due and flushes.
    // `on_event` receives every host_event that is not session traffic from the server.
    template <class Visitor> inline std::size_t update(usec now, Visitor &&on_event) noexcept {
        return update_with_inputs(now, on_event, [this](tick) noexcept { auto in=latched_; latched_=continued_input<G>(in); return in; });
    }

    // Read one immutable packet per new prediction, even when several ticks
    // are due. Reconciliation uses the stored packets without calling input_at.
    template <class Visitor, class Lookup>
    inline std::size_t update_with_inputs(usec now, Visitor &&on_event, Lookup &&input_at) noexcept {
        static_assert(std::is_nothrow_invocable_r_v<input_type, Lookup &, tick> ||
                      std::is_nothrow_invocable_r_v<input_type, Lookup &, tick,usec>);
        if (!status_) return 0;
        Host &host = host_.get();
        pending_ = detail::no_tick;
        host.service(now, [&](const host_event &e) noexcept {
            match (e) {
                case {message_event: const auto &m} if (m.peer == server_ && m.channel == config_.snapshot_channel) => {
                    on_snapshot(m.bytes);
                }
                case {disconnected_event: const auto &d} if (d.peer == server_) => {
                    // A new peer generation must open a new prediction history.
                    ready_=received_any_=false;
                    pending_=acked_=detail::no_tick;
                    latched_={};
                    std::ranges::fill(own_ticks_,detail::no_tick);
                    std::ranges::fill(received_ticks_,detail::no_tick);
                    std::ranges::fill(predicted_ticks_,detail::no_tick);
                    std::ranges::fill(tags_,detail::no_tick);
                    on_event(e);
                }
                case _ => { on_event(e); }
            };
        });
        if (pending_ != detail::no_tick) {
            observe(host,session_phase::correction,true);
            status_ = reconcile(now);
            observe(host,session_phase::correction,false);
            if (!status_) return 0;
        }
        std::size_t ran = 0;
        if (ready_) {
            ran = clock_.run(now, config_.max_catch_up, [&](usec at) noexcept {
                if (config_.prediction_window && tick_ - applied_ >= config_.prediction_window) return false;
                const auto t=tick_+1;
                const auto h=t%config_.history;
                observe(host,session_phase::prediction,true);
                if(own_ticks_[h]==t) status_=predict_once(own_[h]);
                else if constexpr(std::is_nothrow_invocable_r_v<input_type,Lookup&,tick,usec>)
                    status_=predict_once(input_at(t,at));
                else status_=predict_once(input_at(t));
                observe(host,session_phase::prediction,false);
                return status_.has_value();
            }, [&] noexcept { return config_.interval(tick_) + (period_ - config_.tick_length); });
            if (!status_) return ran;
            // A lost first baseline acknowledgement can leave the entire window full.
            // Retry the immutable batch at most once per period, without sampling again.
            if (ran) last_batch_ = now;
            else if (config_.prediction_window && tick_ - applied_ >= config_.prediction_window &&
                     now > last_batch_ && now - last_batch_ >= config_.interval(tick_)) {
                send_inputs();
                last_batch_ = now;
            }
            clock_.settle(now, config_.interval(tick_) + (period_ - config_.tick_length), config_.retain_debt);
        }
        (void)host.flush(now);
        return ran;
    }

    inline bool ready() const noexcept { return ready_ && status_.has_value(); } // a first snapshot has arrived
    inline std::uint8_t slot() const noexcept { return slot_; }
    inline const state_type &current() const noexcept { return held_.current(); }
    inline const state_type &previous() const noexcept { return held_.previous(); }
    inline tick current_tick() const noexcept { return tick_; }
    presentation_interval interval() const noexcept { return {clock_.last_at,clock_.next_at}; }
    bool copy_prediction(tick t, state_type &out) const noexcept {
        if (!ready() || !config_.compares() || t<=applied_ || t>tick_) return false;
        auto i=t%config_.history;
        if (tags_[i]!=t) return false;
        layout::load(out, {images_.data()+i*state_bytes,state_bytes});
        return true;
    }
    inline tick server_tick() const noexcept { return applied_; } // newest snapshot applied
    // Copy only replicated fields. A caller can bind a separate presentation world
    // without borrowing history storage or disturbing the live predictor.
    inline result<tick> copy_confirmed(state_type &out) const noexcept {
        if (!ready()) return std::unexpected(error::not_connected);
        const auto slot = applied_ % config_.history;
        if (received_ticks_[slot] != applied_) return std::unexpected(error::invalid_argument);
        layout::load(out, {received_.data() + slot * state_bytes, state_bytes});
        return applied_;
    }
    inline float alpha(usec now) const noexcept {
        return detail::interpolation(now, clock_.last_at, config_.cadence.numerator ? clock_.next_at - clock_.last_at : period_);
    }
    // state_hash128 of the predicted replicated bytes after `t`, while `t` is in the window.
    inline result<hash128> predicted_hash(tick t) const noexcept {
        const std::size_t h = t % config_.history;
        if (!config_.digests() || predicted_ticks_[h] != t)
            return std::unexpected(error::invalid_argument);
        return predicted_[h];
    }
    inline const step_status<G> &status() const noexcept { return status_; }
    inline const session_stats &stats() const noexcept { return stats_; }

private:
    client_session(Host &host, peer_id server, const session_config &config, Replay replay)
        : replay_policy_(std::move(replay)), host_(host), server_(server), config_(config), held_(&held_status_),
          period_(config.tick_length), own_(config.history, &held_status_),
          own_ticks_(config.history, &held_status_, detail::unset_tick),
          others_(shares_inputs<G>?config.max_players:0, &held_status_),
          step_inputs_(width(), &held_status_),
          received_(std::size_t{config.history} * state_bytes, &held_status_),
          received_ticks_(config.history, &held_status_, detail::unset_tick),
          predicted_(config.digests() ? config.history : 0, &held_status_),
          predicted_ticks_(config.digests() ? config.history : 0, &held_status_, detail::unset_tick),
          zero_(state_bytes, &held_status_, detail::zero_byte),
          message_(sizeof(detail::input_header) + history_budget<G>(config.input_redundancy), &held_status_) {}

    inline void note(std::uint64_t &counter, trace_kind kind, std::uint64_t value) noexcept {
        ++counter;
        config_.trace.on_trace(trace_event{kind, server_, value});
    }

    inline void on_snapshot(std::span<const std::byte> bytes) noexcept {
        detail::snapshot_header h;
        if (bytes.size() < sizeof h) {
            ++stats_.malformed;
            return;
        }
        std::memcpy(&h, bytes.data(), sizeof h);
        auto inputs=bytes.subspan(sizeof h);
        if constexpr(shares_inputs<G>) {
            // Keep the last accepted controls until the whole snapshot is verified.
            for(auto &in:step_inputs_)
                if(!read_input<G>(inputs,in)) {++stats_.malformed;return;}
        }
        const auto inputs_bytes=bytes.size()-sizeof h-inputs.size();
        if (h.players != config_.max_players || h.slot >= config_.max_players ||
            bytes.size() != sizeof h + inputs_bytes + h.delta_bytes + (verify_snapshots<G> ? sizeof(hash128) : 0) || h.disclosure != std::uint16_t(G::disclosure)) {
            ++stats_.malformed;
            return;
        }
        if (received_any_ && h.tick <= newest_received_)
            return; // sequenced delivery already drops these; a stale one is harmless
        std::span<const std::byte> baseline(zero_.data(), state_bytes);
        if (h.baseline != detail::no_tick) {
            const std::size_t b = h.baseline % config_.history;
            if (h.baseline >= h.tick || h.tick - h.baseline >= config_.history || received_ticks_[b] != h.baseline) {
                note(stats_.missing_baselines, trace_kind::missing_baseline, h.tick);
                acked_ = detail::no_tick; // ask for a full snapshot
                return;
            }
            baseline = received_.window(b * state_bytes, state_bytes);
        }
        const std::size_t at = h.tick % config_.history;
        // A malformed delta may wrap over a pending correction or live baseline.
        // Decode and verify off-ring before committing the entire image.
        auto out = scratch_.window(0,state_bytes);
        const auto decoded = hoshino::delta::sparse_decode(baseline, bytes.subspan(sizeof h + inputs_bytes, h.delta_bytes), out);
        if (!decoded) {
            ++stats_.malformed;
            acked_ = detail::no_tick;
            return;
        }
        hash128 hash{};
        if (verify_snapshots<G> || config_.digests()) hash = digest(out);
        if constexpr (verify_snapshots<G>) {
            hash128 expected;
            std::memcpy(&expected, bytes.data() + sizeof h + inputs_bytes + h.delta_bytes, sizeof expected);
            if (hash != expected) {
                note(stats_.desyncs, trace_kind::desync, h.tick);
                acked_ = detail::no_tick;
                return;
            }
        }
        std::memcpy(received_.data()+at*state_bytes,out.data(),state_bytes);
        received_ticks_[at] = h.tick;
        received_any_ = true;
        newest_received_ = h.tick;
        acked_ = h.tick;
        ++stats_.snapshots_received;
        stats_.snapshot_bytes += bytes.size();
        if constexpr(shares_inputs<G>)
            for(unsigned i=0;i<config_.max_players;++i)
                others_[i]=continued_input<G>(step_inputs_[i]);
        pending_ = h.tick;
        pending_hash_ = hash;
        lead_ = h.lead;
        pending_slot_ = h.slot;
    }

    [[=hoshino::hot]] inline step_status<G> reconcile(usec now) noexcept {
        const tick s = pending_;
        const std::size_t at = s % config_.history;
        if (config_.digests() && predicted_ticks_[at] == s && predicted_[at] != pending_hash_)
            note(stats_.mispredictions, trace_kind::misprediction, s);
        // Stage the entire correction. No partially replayed image or speculative
        // history entry becomes observable if a later step fails.
        auto &next = held_.spare(0);
        auto &prior = held_.spare(1);
        tick end = tick_;
        auto period = period_;
        const auto target = static_cast<std::int64_t>(config_.input_lead);
        if (!ready_ || lead_ < -8 || lead_ > target + 16) {
            // Anchor large corrections to the snapshot. Several successive
            // snapshots may describe the same pre-adjustment input window.
            // Adding each stale lead error to the running clock compounds it.
            const auto rtt = host_.get().stats(server_).transform([](const peer_stats &p) { return p.srtt; }).value_or(usec{0});
            end = s + static_cast<tick>(rtt.count() / config_.tick_length.count()) + config_.input_lead + 1;
            // Leave room to sample and send the input that acknowledges a full snapshot.
            // Filling the window with replay alone would stall both peers until history expires.
            if (config_.prediction_window && end - s >= config_.prediction_window)
                end = s + config_.prediction_window - 1;
        } else {
            const auto step = config_.tick_length / 32;
            period = lead_ < target ? config_.tick_length - step
                    : lead_ > target + 2 ? config_.tick_length + step
                    : config_.tick_length;
        }
        if (end < s)
            end = s;
        if (config_.prediction_window && end - s > config_.prediction_window)
            end = s + config_.prediction_window;
        if (end - s >= config_.history) // cannot resimulate further than the window
            end = s + config_.history - 1;
        // Apply timing and acknowledgements even when the speculative suffix is reusable.
        const bool same_slot = slot_ == pending_slot_;
        if (ready_ && same_slot && end == tick_ && end > s && lead_ >= -8 && lead_ <= target + 16 &&
            reusable(s, at)) {
            period_ = period;
            ++stats_.skipped_replays;
            stats_.skipped_ticks += end - s;
            applied_ = s;
            return {};
        }
        next = held_.current();
        layout::load(next, received_.window(at * state_bytes, state_bytes));
        prior = next;
        // A private-world policy can omit intermediate images only when
        // neither diagnostic hashes nor exact reconciliation consumes them.
        if constexpr (!std::same_as<Replay, std::monostate>) {
            if (!config_.digests() && !config_.compares()) {
                replay_private(next, prior, s, end)??;
            } else replay_images(next, prior, s, end, at)??;
        } else replay_images(next, prior, s, end, at)??;
        slot_ = pending_slot_;
        period_ = period;
        if (!ready_) {
            first_ = end + 1;
            clock_.start(now, config_.interval(end) + (period_ - config_.tick_length));
        } else if (end + 1 < first_) {
            first_ = end + 1; // a backward re-anchor: the next prediction is the first input again
        }
        held_.replace(); // next and prior (spares 0 and 1) become current and previous
        applied_ = s;
        tick_ = end;
        ready_ = true;
        stats_.resimulated_ticks += end - s;
        return {};
    }

    // Apply the same deterministic effect checks as the ordinary game step
    // to the complete policy, including the effective-input callback.
    [[=hoshino::pure]] inline step_status<G> replay_private(state_type &next, state_type &prior,
                                                          tick start, tick end) noexcept
        requires (!std::same_as<Replay, std::monostate>) {
        return replay_policy_.run(next, prior, start, end, [&](tick t) noexcept {
            return effective_inputs(t, pending_slot_);
        });
    }

    inline step_status<G> replay_images(state_type &next, state_type &prior, tick s, tick end,
                                        std::size_t at) noexcept {
        if (end == s) {
            if constexpr (requires { G::restore(next, s); })
                G::restore(next, s)??;
        }
        if (config_.digests()) replay_[at] = pending_hash_;
        for (tick offset = 1; offset <= end - s; ++offset) {
            const auto t = s + offset;
            prior = next;
            predict(next,t,pending_slot_)??;
            remember(t, next, replay_);
        }
        if (config_.digests()) for (tick offset = 0; offset <= end - s; ++offset) {
            const auto t = s + offset;
            const auto index = t % config_.history;
            predicted_[index] = replay_[index];
            predicted_ticks_[index] = t;
        }
        return {};
    }

    std::size_t width() const noexcept {return shares_inputs<G>?config_.max_players:1u;}
    step_status<G> predict(state_type& image,tick t,std::uint8_t slot) noexcept {
        auto inputs=effective_inputs(t,slot);
        if constexpr(shares_inputs<G>) return run_step<G>(image,inputs,t);
        else if constexpr(std::is_void_v<step_result<G>>) {
            G::predict(image,inputs[0],slot,t);
            return {};
        } else return G::predict(image,inputs[0],slot,t);
    }
    // A lead jump can span unsampled ticks. Only an earlier immutable
    // packet can supply held controls. submit() belongs to a future tick.
    input_type recorded(tick t) const noexcept {
        const auto index=t%config_.history;
        if(own_ticks_[index]==t) return own_[index];
        for(unsigned age=1;age<config_.history && age<t;++age) {
            auto prior=(t-age)%config_.history;
            if(own_ticks_[prior]==t-age) return continued_input<G>(own_[prior]);
        }
        return {};
    }
    inline std::span<const input_type> effective_inputs(tick t, std::uint8_t slot) noexcept {
        if constexpr(shares_inputs<G>)
            for (std::uint32_t i = 0; i < config_.max_players; ++i) step_inputs_[i] = others_[i];
        step_inputs_[shares_inputs<G>?slot:0] = recorded(t);
        return step_inputs_;
    }

    // Only the deterministic, complete state contract may enable this optimization.
    // Every speculative step must have used exactly the input this replay would use.
    bool reusable(tick s, std::size_t at) const noexcept {
        if (!config_.compares() || tags_[at] != s || tick_ - s >= config_.history) return false;
        if (std::memcmp(images_.data() + at * state_bytes, received_.data() + at * state_bytes, state_bytes))
            return false;
        for (tick i = 1; i <= tick_ - s; ++i) {
            const auto t = s + i;
            const auto h = t % config_.history;
            if (tags_[h] != t || own_ticks_[h] != t) return false;
            for (unsigned j = 0; j < width(); ++j) {
                const auto &expected = !shares_inputs<G> || j == slot_ ? own_[h] : others_[j];
                if (std::memcmp(&expected, &used_[h * width() + j], sizeof(input_type))) return false;
            }
        }
        return true;
    }
    void remember(tick t, const state_type &state, detail::fixed_array<hash128> &hashes) noexcept {
        if (!config_.compares() && !config_.digests()) return;
        const auto h = t % config_.history;
        // Decoding has committed its result before prediction or replay starts.
        auto image = config_.compares() ? images_.window(h * state_bytes, state_bytes)
                                        : scratch_.window(0, state_bytes);
        layout::save(state, image);
        if (config_.compares()) {
            std::memcpy(used_.data() + h * width(), step_inputs_.data(), width() * sizeof(input_type));
            tags_[h] = t;
        }
        if (config_.digests()) hashes[h] = digest(image);
    }
    hash128 digest(std::span<const std::byte> bytes) noexcept {
        ++stats_.state_hash_calls;
        stats_.state_hash_bytes += bytes.size();
        return state_hash128(bytes);
    }

    [[=hoshino::hot]] inline step_status<G> predict_once(const input_type &packet) noexcept {
        const tick t = tick_ + 1;
        const std::size_t h = t % config_.history;
        own_[h] = packet;
        own_ticks_[h] = t;
        if constexpr(requires { G::continue_input(packet); })
            latched_=continued_input<G>(packet);
        held_.spare(0) = held_.current();
        predict(held_.spare(0),t,slot_)??;
        held_.advance(0); // one copy per predicted tick: the prediction is published by renaming
        remember(t, held_.current(), predicted_);
        if (config_.digests()) predicted_ticks_[h] = t;
        tick_ = t;
        ++stats_.ticks;
        send_inputs();
        return {};
    }

    inline void send_inputs() noexcept {
        auto prior=[&](tick t) noexcept -> const input_type* {
            if(!t) return nullptr;
            auto k=(t-1)%config_.history;
            return own_ticks_[k]==t-1?&own_[k]:nullptr;
        };
        if (tick_ < first_) return; // no input of this anchor yet (reconcile keeps tick_ >= first_ - 1)
        const tick span = tick_ - first_ + 1;
        std::uint32_t count = std::min<std::uint32_t>(config_.input_redundancy, span);
        if constexpr(tagged_input<G>) {
            auto room=history_budget<G>(count);
            for(unsigned age=0;age<count;++age) {
                const auto in=recorded(tick_-age);
                const auto n=encoded_size<G>(in,prior(tick_-age));
                if(!n || n>sizeof(in) || !G::valid_input(in)) {++stats_.send_errors;return;}
                if(n>room || (age>=2 && n>G::normal_bytes)) {count=age;break;}
                room-=n;
                // Do not repeatedly retransmit the same large sample.
                if(n>G::normal_bytes) count=std::min(count,age?age+1:2u);
            }
        }
        if (!count) { // even the newest input exceeds the budget: send nothing rather than an empty batch
            ++stats_.send_errors;
            return;
        }
        const detail::input_header header{.newest = tick_, .acked = acked_, .count = count};
        std::memcpy(message_.data(), &header, sizeof header);
        std::byte *at = message_.data() + sizeof header;
        for (unsigned age=count;age;--age) {
            const auto in=recorded(tick_-(age-1));
            auto base=prior(tick_-(age-1));
            const auto n=encoded_size<G>(in,base);
            write_input<G>({at,n},in,base);at+=n;
        }
        const auto sent = host_.get().send(server_, config_.input_channel, proto::delivery::sequenced, priority::high,
                                           std::span<const std::byte>(message_.data(), at - message_.data()));
        stats_.send_errors += !sent.has_value();
    }

    [[no_unique_address]] Replay replay_policy_;
    std::reference_wrapper<Host> host_;
    peer_id server_;
    session_config config_;
    // Every buffer is allocated at open through held_status_; open_with reports a failure as error::allocation_failed.
    detail::allocation_status held_status_{};
    detail::image_ring<state_type, 4> held_;
    detail::fixed_array<hash128> replay_{config_.digests() ? config_.history : 0, &held_status_};
    detail::fixed_array<std::byte> images_{config_.compares() ? config_.history * state_bytes : 0, &held_status_};
    detail::fixed_array<std::byte> scratch_{state_bytes, &held_status_};
    detail::fixed_array<input_type> used_{config_.compares() ? config_.history * width() : 0, &held_status_};
    detail::fixed_array<tick> tags_{config_.compares() ? config_.history : 0, &held_status_, detail::unset_tick};
    std::uint8_t pending_slot_{};
    input_type latched_{};
    tick tick_ = 0, first_ = 0, applied_ = 0, newest_received_ = 0;
    tick acked_ = detail::no_tick, pending_ = detail::no_tick;
    hash128 pending_hash_{};
    std::int32_t lead_ = 0;
    std::uint8_t slot_ = 0;
    bool ready_ = false, received_any_ = false;
    usec period_;
    tick_clock clock_{};
    usec last_batch_{0};
    detail::fixed_array<input_type> own_; // [tick % history]
    detail::fixed_array<tick> own_ticks_;
    detail::fixed_array<input_type> others_, step_inputs_;
    detail::fixed_array<std::byte> received_; // [tick % history][state_bytes], verified snapshots
    detail::fixed_array<tick> received_ticks_;
    detail::fixed_array<hash128> predicted_; // [tick % history], hashes of predicted states
    detail::fixed_array<tick> predicted_ticks_;
    detail::fixed_array<std::byte> zero_, message_;
    step_status<G> status_{};
    session_stats stats_{};
};
}
