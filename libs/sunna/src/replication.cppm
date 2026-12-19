export module sunna:replication;
import std;
import hoshino;
import :api;
import :wire;
import :peer;
import :host;
import :trace;

export namespace sunna {
using tick = std::uint32_t;

struct local_tag {};
struct verbatim {};
struct base_only { std::meta::info type; };
inline constexpr local_tag local{};

struct baseline_xor {
    std::uint32_t word{};
};
struct replicated_tag {};
// Member annotation: `[[=sunna::replicated]] std::array<position, 64> pos;`
inline constexpr replicated_tag replicated{};

enum class input_disclosure : std::uint16_t { shared=1, owner_only=2 };
struct tick_clock {
    usec next_at{0}, last_at{0};
    constexpr void start(usec now, usec first) noexcept {
        next_at = now + first;
        last_at = now;
    }
    // Runs step(deadline) for every due tick, at most `limit`. A step returning false stops
    // the loop without consuming its deadline; `step_length()` gives the next interval.
    template <class Step, class Length>
    constexpr std::size_t run(usec now, std::uint32_t limit, Step &&step, Length &&step_length) noexcept {
        std::size_t ran = 0;
        while (now >= next_at && ran < limit) {
            if (!step(next_at)) break;
            last_at = next_at;
            next_at += step_length();
            ++ran;
        }
        return ran;
    }
    // Behind by more than the catch-up limit: unless debt is retained, restart from now.
    constexpr void settle(usec now, usec step_length, bool retain_debt) noexcept {
        if (!retain_debt && now >= next_at) start(now, step_length);
    }
};
enum class reconciliation { replay, exact };
struct tick_rate {
    std::uint32_t numerator{}, denominator{1};
    // Difference of consecutive floor deadlines. Reduce the fractional product
    // before multiplying by the tick so the entire 32-bit tick range fits.
    constexpr usec interval(tick after, usec fallback) const noexcept {
        if (!numerator) return fallback;
        auto span = 1'000'000ull * denominator;
        auto rem = span % numerator;
        return usec{static_cast<std::int64_t>(span / numerator +
            ((rem * after) % numerator + rem >= numerator))};
    }
};
struct session_config {
    [[=hoshino::bound{1,64}]] std::uint8_t max_players = 8;        // input slots, local and remote (at most 64)
    [[=hoshino::bound{1000,~0ull}]] usec tick_length{16'667};            // 60 Hz
    [[=hoshino::bound{2,1024}]] std::uint32_t history = 32;          // ticks kept for baselines and resimulation (2..1024)
    [[=hoshino::bound{1,~0u}]] std::uint32_t snapshot_interval = 1; // ticks between snapshots
    [[=hoshino::bound{1,~0u}]] std::uint32_t input_redundancy = 8;  // inputs per client datagram
    std::uint32_t input_lead = 2;        // ticks of slack the client aims its inputs to arrive with
    [[=hoshino::bound{1,~0u}]] std::uint32_t max_catch_up = 8;      // ticks one update() may run; older time is dropped
    [[=hoshino::bound{0,proto::max_channels-1}]] std::uint8_t input_channel = 14;
    [[=hoshino::bound{0,proto::max_channels-1}]] std::uint8_t snapshot_channel = 15;
    bool prediction_diagnostics = false;
    [[=hoshino::bound{0,std::to_underlying(reconciliation::exact)}]] reconciliation correction = reconciliation::replay;
    std::size_t comparison_budget = 0;
    constexpr bool compares() const noexcept { return correction != reconciliation::replay; }
    constexpr bool digests() const noexcept {
        return prediction_diagnostics;
    }
    trace_ref trace{}; // player_joined/left/refused (server); misprediction, desync, missing_baseline (client)
    tick_rate cadence{};
    bool retain_debt{};
    bool manual_admission{}; // application authorizes a connected peer before sharing snapshots
    std::uint32_t prediction_window{}; // zero retains the existing history limit
    constexpr usec interval(tick after) const noexcept { return cadence.interval(after, tick_length); }
};

constexpr result<void> validate(const session_config &c) noexcept {
    if (!c.cadence.denominator || c.prediction_window >= c.history ||
        (c.cadence.numerator && (c.interval(0).count() < 1000 ||
            c.tick_length < c.interval(0) || c.tick_length > c.interval(0)+usec{1})))
        return std::unexpected(error::invalid_argument);
    if (!hoshino::validate(c) || c.snapshot_interval >= c.history ||
        c.input_redundancy > c.history || c.input_channel == c.snapshot_channel)
        return std::unexpected(error::invalid_argument);
    return {};
}

struct player_joined {
    peer_id peer; // peer_id{} for a local player
    std::uint8_t slot;
};
struct player_left {
    peer_id peer;
    std::uint8_t slot;
};

// Optional measurement hook on instrumented hosts. Normal hosts instantiate
// no clock reads. The game step itself remains pure.
enum class session_phase { simulation,correction,prediction };
template<class Host> inline void observe(Host& host,session_phase phase,bool begin) noexcept {
    if constexpr(requires { {host.observe(phase,begin)} noexcept; }) host.observe(phase,begin);
}
struct session_stats {
    std::uint64_t ticks = 0;              // steps run (predicted ones too, on a client)
    std::uint64_t snapshots_sent = 0;
    std::uint64_t full_snapshots = 0;     // sent against zero bytes (no usable baseline)
    std::uint64_t snapshot_bytes = 0;     // encoded snapshot payloads sent or received
    std::uint64_t snapshots_received = 0; // decoded, optionally verified
    std::uint64_t inputs_received = 0;    // input datagrams accepted
    std::uint64_t inputs_late = 0;        // input datagrams whose newest tick was already stepped
    std::uint64_t inputs_missing = 0;     // slot-ticks stepped with a repeated input
    std::uint64_t state_hash_calls{}, state_hash_bytes{}, skipped_replays{}, skipped_ticks{};
    std::uint64_t mispredictions = 0;     // predicted hash differed from the snapshot's
    std::uint64_t resimulated_ticks = 0;
    std::uint64_t desyncs = 0;            // a decoded snapshot's hash differed from its header
    std::uint64_t missing_baselines = 0;  // a delta against a snapshot this client no longer holds
    std::uint64_t malformed = 0;          // session messages of the wrong size or shape
    std::uint64_t refused_players = 0;    // connections refused because every slot was taken
    std::uint64_t send_errors = 0;
};

inline constexpr std::uint32_t session_full_reason = 0x5e55'0001;
}

namespace sunna::detail {
constexpr float interpolation(usec now, usec last, usec duration) noexcept {
    if (now <= last) return 0.0f;
    const auto elapsed = now - last;
    if (elapsed >= duration) return 1.0f;
    return static_cast<float>(elapsed.count()) / static_cast<float>(duration.count());
}
static_assert(interpolation(usec{0}, usec{~0ull}, usec{10}) == 0);
static_assert(interpolation(usec{~0ull-5}, usec{~0ull-10}, usec{10}) == .5f);
static_assert(interpolation(usec{~0ull}, usec{~0ull-10}, usec{10}) == 1);

struct replicated_field {
    std::meta::info member;
    std::size_t offset, size;
};
struct replicated_run {
    std::size_t src_offset, dst_offset, size;
    std::uint32_t xor_word;
};

consteval bool has_custom_replication(std::meta::info type) {
    using namespace std::meta;
    type = dealias(remove_cv(type));
    if (is_array_type(type)) return has_custom_replication(remove_extent(type));
    if (!is_class_type(type)) return false;
    if (annotation_of<::sunna::local_tag>(type).has_value()) return true;
    if (is_std_array(type)) return has_custom_replication(template_arguments_of(type)[0]);
    for (auto b : bases_of(type, access_context::unchecked()))
        if (has_custom_replication(type_of(b))) return true;
    for (auto m : nonstatic_data_members_of(type, access_context::unchecked())) {
        if (hoshino::reserved_gap(m) || annotation_of<::sunna::local_tag>(m).has_value() ||
            !annotations_of_with_type(m, ^^::sunna::baseline_xor).empty() ||
            has_custom_replication(type_of(m)))
            return true;
    }
    return false;
}

consteval void collect_runs(std::meta::info type, std::size_t base_src, std::size_t &dst,
                            std::vector<replicated_run> &out, fnv *fp = nullptr, bool root = false,
                            std::vector<replicated_field> *fields = nullptr) {
    using namespace std::meta;
    type = dealias(remove_cv(type));
    if (is_class_type(type) && annotation_of<::sunna::local_tag>(type).has_value()) return;
    if (is_array_type(type) || is_std_array(type)) {
        auto element = is_array_type(type) ? remove_extent(type) : template_arguments_of(type)[0];
        auto count = is_array_type(type) ? extent(type, 0) : tuple_size(type);
        if (fp) fp->add(count);
        for (std::size_t i = 0; i < count; ++i)
            collect_runs(element, base_src + i * size_of(element), dst, out, i ? nullptr : fp);
        return;
    }
    for (auto b : bases_of(type, access_context::unchecked()))
        collect_runs(type_of(b), base_src + offset_of(b).bytes, dst, out, fp, root, fields);
    for (auto m : nonstatic_data_members_of(type, access_context::unchecked())) {
        if (root && !annotation_of<::sunna::replicated_tag>(m)) continue;
        if (hoshino::reserved_gap(m) || annotation_of<::sunna::local_tag>(m).has_value()) continue;
        if (fields) fields->push_back({m,dst,0});
        if (is_bit_field(m)) reject("replicated member cannot be a bit-field", m);
        const auto mt = dealias(remove_cv(type_of(m)));
        const auto src = base_src + offset_of(m).bytes;
        const auto xors = annotations_of_with_type(m, ^^::sunna::baseline_xor);
        if (!xors.empty()) {
            if (xors.size()!=1 || has_custom_replication(mt)) reject("baseline_xor requires a single whole value",m);
            const auto word = extract<::sunna::baseline_xor>(constant_of(xors.front())).word;
            const auto sz = size_of(mt);
            if (auto why = wire_violation(mt); !why.empty()) reject("[[=sunna::baseline_xor]]: " + why, m);
            if (sz % 4 != 0 || !padding_free(mt))
                reject("[[=sunna::baseline_xor]]: requires padding-free 4-byte-multiple type", m);
            if (fp) { fp->add(identifier_of(m)); fp->add(word); fold_type(*fp, mt); }
            out.push_back({src, dst, sz, word});
            dst += sz;
            continue;
        }
        auto base = annotation_of<::sunna::base_only>(m);
        if (base) {
            auto target = base->type;
            bool found = false;
            for (auto b : bases_of(mt, access_context::unchecked())) {
                if (type_of(b) != target) continue;
                if (fp) fp->add(identifier_of(m));
                collect_runs(target, src + offset_of(b).bytes, dst, out, fp);
                found = true;
            }
            if (!found) reject("sunna: expected a direct base", m);
            continue;
        }
        if (!annotation_of<::sunna::verbatim>(m) && has_custom_replication(mt)) {
            if (fp) fp->add(identifier_of(m));
            collect_runs(mt, src, dst, out, fp);
            continue;
        }
        if (auto why = wire_violation(mt); !why.empty()) reject("[[=sunna::replicated]]: " + why, m);
        if (!padding_free(mt)) reject("[[=sunna::replicated]]: padding bytes in member", m);
        const auto sz = size_of(mt);
        if (fp) { fp->add(identifier_of(m)); fold_type(*fp, mt); }
        if (!out.empty() && !out.back().xor_word && out.back().src_offset + out.back().size == src)
            out.back().size += sz;
        else
            out.push_back({src, dst, sz, 0});
        dst += sz;
    }
}

// Keep field offsets for consumers that audit per-field wire costs. The
// runtime copier needs only the shorter list of contiguous runs.
consteval std::vector<replicated_field> replicated_fields(std::meta::info state) {
    std::vector<replicated_field> fields;
    std::vector<replicated_run> runs;
    std::size_t end=0;
    collect_runs(state,0,end,runs,nullptr,true,&fields);
    for (auto &f : fields | std::views::reverse) {
        f.size=end-f.offset;
        end=f.offset;
    }
    return fields;
}

consteval std::vector<replicated_run> replicated_runs(std::meta::info state, fnv *fp = nullptr) {
    using namespace std::meta;
    std::vector<replicated_run> out;
    std::size_t dst = 0;
    collect_runs(state, 0, dst, out, fp, true);
    if (out.empty()) reject("sunna::game: the state has no [[=sunna::replicated]] members", state);
    return out;
}

consteval std::meta::info step_of(std::meta::info game) {
    using namespace std::meta;
    for (info m : members_of(game, access_context::unchecked()))
        if (is_function(m) && has_identifier(m) && identifier_of(m) == "step")
            return m;
    reject("sunna::game: no static step(state &, std::span<const input>, sunna::tick) noexcept", game);
}

inline constexpr auto impure = hoshino::impure_effects;

consteval void check_game(std::meta::info game, std::meta::info input) {
    using namespace std::meta;
    if (auto why = wire_violation(input); !why.empty())
        reject("sunna::game: the input type: " + why, game);
    if (!padding_free(input))
        reject("sunna::game: the input type has padding bytes", game);
    std::meta::effects::require(step_of(game), impure,
                    "sunna::game: step must be pure (no allocation, I/O, blocking, exceptions, "
                    "static writes, nondeterminism or opaque calls): ");
}

struct [[=::sunna::wire{}]] input_header {
    std::uint32_t newest; // tick of the last input in the datagram
    std::uint32_t acked;  // newest snapshot decoded, or no_tick
    std::uint32_t count;  // inputs that follow, oldest first, ending at `newest`
};
struct [[=::sunna::wire{}]] snapshot_header {
    std::uint32_t tick;
    std::uint32_t baseline;     // the snapshot this delta is against, or no_tick (zero bytes)
    std::uint32_t newest_input; // newest input tick received from this client
    std::int32_t lead;          // newest_input - tick when sent
    std::uint32_t delta_bytes;
    std::uint8_t slot;    // the receiving client's slot
    std::uint8_t players; // input slots that follow
    std::uint16_t disclosure;
};
inline constexpr std::uint32_t no_tick = ~0u;

// Raw byte arrays skip initialization. Only the full-snapshot baseline must start at zero.
inline constexpr auto zero_byte = [](std::size_t) noexcept { return std::byte{}; };
inline constexpr auto unset_tick = [](std::size_t) noexcept { return no_tick; };

template <class T, unsigned N> class image_ring {
    static_assert(N >= 2 && N <= 255);
    fixed_array<T> slots_;
    std::array<std::uint8_t, N> order_{}; // [0] current, [1] previous, [2...] spares
    std::size_t at(unsigned i) const noexcept {
        if constexpr (N == 2) return i;
        else return order_[i];
    }

public:
    image_ring() = default;
    explicit image_ring(allocation_status *status) : slots_(N, status) {
        for (unsigned i = 0; i < N; ++i)
            order_[i] = static_cast<std::uint8_t>(i);
    }
    auto &current(this auto &self) noexcept { return self.slots_[self.at(0)]; }
    auto &previous(this auto &self) noexcept { return self.slots_[self.at(1)]; }
    T &spare(unsigned i) noexcept requires(N >= 3) pre(i + 2 < N) { return slots_[order_[2 + i]]; }
    // spare(i) becomes current, current becomes previous, previous becomes spare(i).
    void advance(unsigned i) noexcept requires(N >= 3) pre(i + 2 < N) {
        const auto s = order_[2 + i];
        order_[2 + i] = order_[1];
        order_[1] = order_[0];
        order_[0] = s;
    }
    // spare(0) and spare(1) become current and previous; the replaced pair become those spares.
    void replace() noexcept requires(N >= 4) {
        std::swap(order_[0], order_[2]);
        std::swap(order_[1], order_[3]);
    }
};
}

export namespace sunna {
// Reflected save/load of a state's [[=replicated]] members as one packed byte image.
template <class State> struct replicated_layout {
    static constexpr auto fields = std::define_static_array(detail::replicated_fields(^^State));
    static constexpr auto runs = std::define_static_array(detail::replicated_runs(^^State));
    static constexpr std::size_t bytes = runs.back().dst_offset + runs.back().size;

    static inline void save(const State &s, std::span<std::byte> out) noexcept pre(out.size() == bytes) {
        const auto *base = reinterpret_cast<const std::byte *>(std::addressof(s));
        template for (constexpr auto r : runs)
            detail::copy_run(base + r.src_offset, out.data() + r.dst_offset, r.size, r.xor_word);
    }
    static inline void load(State &s, std::span<const std::byte> in) noexcept pre(in.size() == bytes) {
        auto *base = reinterpret_cast<std::byte *>(std::addressof(s));
        template for (constexpr auto r : runs)
            detail::copy_run(in.data() + r.dst_offset, base + r.src_offset, r.size, r.xor_word);
        if constexpr (requires { { s.after_restore() } noexcept -> std::same_as<void>; }) {
            consteval { std::meta::effects::require(^^State::after_restore, detail::impure, "sunna: after_restore must be pure: "); }
            s.after_restore();
        }
    }
};

template <class G>
concept game = requires { typename G::state; typename G::input; G::disclosure; } &&
               (G::disclosure==input_disclosure::shared || G::disclosure==input_disclosure::owner_only) &&
               std::default_initializable<typename G::state> && std::copyable<typename G::state> &&
               std::default_initializable<typename G::input> && std::is_trivially_copyable_v<typename G::input> &&
               requires(typename G::state &s, std::span<const typename G::input> in, tick t) {
                   { G::step(s, in, t) } noexcept;
               };

template<game G> constexpr auto continued_input(const typename G::input& previous) noexcept {
    if constexpr(requires { G::continue_input(previous); }) {
        static_assert(noexcept(G::continue_input(previous)) && G::input_contract!=0);
        return G::continue_input(previous);
    } else return previous;
}

template <game G> inline constexpr bool verify_snapshots = [] {
    if constexpr (requires { G::verify_snapshots; }) return bool(G::verify_snapshots);
    return false;
}();
template <game G> inline constexpr bool replay_elision_safe = [] {
    if constexpr (requires { G::replay_elision_safe; }) return bool(G::replay_elision_safe);
    return false;
}();
template <game G> consteval std::uint64_t session_fingerprint(std::uint64_t base = protocol_fingerprint) {
    using input_type = typename G::input;
    using state_type = typename G::state;
    detail::fnv f;
    f.add(base);
    f.add(unsigned(G::disclosure));
    f.add(verify_snapshots<G> ? 1u : 0u);
    if constexpr (verify_snapshots<G>) f.add(hoshino::state_digest_id);
    if constexpr(requires { G::input_contract; }) {
        f.add(G::input_contract);
        f.add(requires(input_type in){ G::continue_input(in); } ? 1u : 0u);
    }
    detail::fold_type(f, ^^input_type);
    (void)detail::replicated_runs(^^state_type, &f);
    return f.h;
}

// Per peer. Hosts may carry other traffic, so callers can reserve extra headroom.
struct session_budget {
    std::size_t state_bytes, history_bytes, input_bytes, snapshot_bytes;
    std::size_t client_queue_bytes, server_queue_bytes, comparison_bytes;

    constexpr std::size_t message_bytes() const noexcept { return std::max(input_bytes, snapshot_bytes); }
    constexpr std::size_t queue_bytes() const noexcept { return std::max(client_queue_bytes, server_queue_bytes); }
};

template<game G> inline constexpr bool shares_inputs=G::disclosure==input_disclosure::shared;
inline constexpr std::size_t input_message_limit=proto::datagram_budget-sizeof(proto::datagram_header)
    -proto::frame_overhead(proto::delivery::sequenced,false);
inline constexpr std::size_t single_input_limit=input_message_limit-sizeof(detail::input_header);
template<class G> concept tagged_input=requires(const typename G::input& in) {
    G::input_bytes(in);G::input_bytes(0u);G::normal_bytes;G::valid_input(in);G::input_contract;
};
template<game G> constexpr std::size_t history_budget(std::size_t copies) noexcept {
    if constexpr(tagged_input<G>) {
        // Reserve one repeat for a burst whenever the datagram allows it.
        // Do not multiply a burst by the configured redundancy factor.
        return std::min(single_input_limit,std::max(std::min(copies,std::size_t{2})*sizeof(typename G::input),copies*G::normal_bytes));
    }
    return copies*sizeof(typename G::input);
}
template<game G> constexpr std::size_t encoded_size(const typename G::input& in,const typename G::input* prior=nullptr) noexcept {
    if constexpr(requires {G::input_bytes(in,prior);}) return G::input_bytes(in,prior);
    if constexpr(tagged_input<G>) return G::input_bytes(in);
    else return sizeof(in);
}
template<game G> void write_input(std::span<std::byte> dst,const typename G::input& in,const typename G::input* prior=nullptr) noexcept {
    if constexpr(requires { G::write_wire(dst,in,prior); }) G::write_wire(dst,in,prior);
    else std::memcpy(dst.data(),&in,dst.size());
}
template<game G> bool read_input(std::span<const std::byte>& bytes,typename G::input& in) noexcept {
    std::size_t n=sizeof(in);
    if constexpr(tagged_input<G>) {
        unsigned tag{};
        if(bytes.size()<sizeof tag) return false;
        std::memcpy(&tag,bytes.data(),sizeof tag);
        n=G::input_bytes(tag);
        if(n<sizeof tag || n>sizeof(in)) return false;
        in={};
    }
    if(bytes.size()<n) return false;
    if constexpr(requires {G::read_wire(bytes,in);}) {
        if(!G::read_wire(bytes.first(n),in)) return false;
    } else std::memcpy(&in,bytes.data(),n);
    if constexpr(requires{G::valid_input(in);}) if(!G::valid_input(in)) return false;
    bytes=bytes.subspan(n);
    return true;
}
template<game G> constexpr std::size_t disclosed_bytes(const session_config& c) noexcept {
    if constexpr(shares_inputs<G>) return c.max_players*sizeof(typename G::input);
    return 0;
}
template <game G> constexpr session_budget budget_for(const session_config &c = {}) noexcept {
    constexpr auto state = replicated_layout<typename G::state>::bytes;
    constexpr auto input = sizeof(typename G::input);
    const auto outgoing=sizeof(detail::input_header)+history_budget<G>(c.input_redundancy);
    const auto snapshot = sizeof(detail::snapshot_header) + disclosed_bytes<G>(c) + hoshino::delta::sparse_bound(state) + (verify_snapshots<G> ? sizeof(hash128) : 0);
    const auto sends = c.snapshot_interval
        ? (std::size_t{c.max_catch_up} + c.snapshot_interval - 1) / c.snapshot_interval : 0;
    return {state, c.history * state, outgoing, snapshot,
            plan_frames(proto::delivery::sequenced, outgoing).queue_bytes * c.max_catch_up,
            plan_frames(proto::delivery::sequenced, std::min(snapshot,input_message_limit)).queue_bytes * sends,
            c.compares() ? c.history * (state + (shares_inputs<G>?c.max_players:1u) * input + sizeof(tick)) : 0};
}

template <game G> constexpr result<session_budget> check_budget(const session_config &c, const peer_config &p,
                                                               bool server) noexcept {
    validate(c)??;
    if (c.input_channel >= p.channels || c.snapshot_channel >= p.channels)
        return std::unexpected(error::invalid_argument);
    if constexpr(tagged_input<G>) {
        if(sizeof(typename G::input)>single_input_limit) return std::unexpected(error::message_too_large);
    }
    const auto b = budget_for<G>(c);
    if (!server && c.compares()) {
        if (!replay_elision_safe<G>) return std::unexpected(error::invalid_argument);
        if (b.comparison_bytes > c.comparison_budget) return std::unexpected(error::capacity_exhausted);
    }
    if (b.message_bytes() > p.max_message_bytes || b.message_bytes() > proto::max_fragments * proto::max_fragment_payload)
        return std::unexpected(error::message_too_large);
    if(server && plan_frames(proto::delivery::reliable_unordered,b.snapshot_bytes).count>p.max_in_flight)
        return std::unexpected(error::capacity_exhausted);
    if ((server ? b.server_queue_bytes : b.client_queue_bytes) > p.unreliable_queue_bytes)
        return std::unexpected(error::capacity_exhausted);
    return b;
}

template <game G, std::uint64_t Base = protocol_fingerprint>
constexpr result<host_config> host_config_for(const session_config &c, host_config base = {}) noexcept {
    validate(c)??;
    const auto b = budget_for<G>(c);
    if (b.message_bytes() > proto::max_fragments * proto::max_fragment_payload)
        return std::unexpected(error::message_too_large);
    auto &p = base.peer;
    p.max_message_bytes = std::max<std::uint32_t>(p.max_message_bytes, static_cast<std::uint32_t>(b.message_bytes()));
    const auto frames = plan_frames(proto::delivery::reliable_unordered, b.snapshot_bytes).count;
    p.max_in_flight = std::max<std::uint32_t>(p.max_in_flight, std::bit_ceil(static_cast<std::uint32_t>(frames)));
    p.unreliable_queue_bytes = std::max<std::uint32_t>(p.unreliable_queue_bytes, static_cast<std::uint32_t>(b.queue_bytes()));
    if (base.pool) { // a shared transport pool must admit what each peer may now hold
        auto &pool = *base.pool;
        pool.per_peer_frame_limit = std::max<unsigned>(pool.per_peer_frame_limit, static_cast<unsigned>(frames));
        if (pool.tx_frames < pool.reserved_control_frames || pool.tx_frames - pool.reserved_control_frames < pool.per_peer_frame_limit)
            pool.tx_frames = pool.reserved_control_frames + pool.per_peer_frame_limit;
        pool.unreliable_bytes = std::max<unsigned>(pool.unreliable_bytes, p.unreliable_queue_bytes);
    }
    base.fingerprint = session_fingerprint<G>(Base);
    validate(base)??;
    check_budget<G>(c, p, true)??;
    if (!c.compares() || replay_elision_safe<G>) check_budget<G>(c, p, false)??;
    return base;
}

// host_config_for for single-player over host<null_endpoint>: one peer engine and no listening,
// so a solo session reserves no buffers for 64 remote players.
template <game G, std::uint64_t Base = protocol_fingerprint>
constexpr result<host_config> offline_host_config(const session_config &c) noexcept {
    return host_config_for<G, Base>(c, {.max_peers = 1, .accept_incoming = false});
}

// Preserve a domain's exact error type. Infallible games retain the void step API.
template <game G> using step_result = decltype(G::step(std::declval<typename G::state &>(),
                                                      std::span<const typename G::input>{}, tick{}));
template <game G> using step_status = std::conditional_t<std::is_void_v<step_result<G>>, result<void>, step_result<G>>;

template <game G> inline step_status<G> run_step(typename G::state &s,
                                                 std::span<const typename G::input> in, tick t) noexcept {
    if constexpr (std::is_void_v<step_result<G>>) {
        G::step(s, in, t);
        return {};
    } else {
        static_assert(std::same_as<typename step_result<G>::value_type, void>);
        return G::step(s, in, t);
    }
}
}
