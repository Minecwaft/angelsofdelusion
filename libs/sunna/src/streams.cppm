export module sunna:streams;
import std;
import hoshino;
import :api;
import :wire;
import :peer;
import :rpc;
import :prediction;

export namespace sunna {
enum class trigger { direct, every_tick, periodic, changed, requested };
enum class delivery { ordered, reliable, replaceable, disposable };
enum class retention { required, refreshed, transient };

enum class zero_policy { exact, equivalent };

template<trigger When, delivery How, retention Keep, unsigned Period = 1, bool Compare = false,
         zero_policy Zero = zero_policy::exact>
struct stream_policy {
    static_assert(Period && (When == trigger::periodic || Period == 1));
    static_assert(!Compare || When == trigger::changed);
    static_assert(Keep != retention::required || How == delivery::ordered || How == delivery::reliable,
                  "sunna: required updates must be reliable");
    static_assert(Keep != retention::refreshed || When == trigger::periodic || When == trigger::every_tick,
                  "sunna: refreshed state needs a periodic sender");
    static_assert(How != delivery::disposable || Keep == retention::transient,
                  "sunna: disposable messages must be transient");
    static constexpr auto when = When;
    static constexpr auto how = How;
    static constexpr auto period = Period;
    static constexpr bool compare = Compare;
    static_assert(Compare || Zero == zero_policy::exact);
    static constexpr auto zeros = Zero;
    static constexpr auto transport = How == delivery::ordered ? proto::delivery::reliable_ordered :
        How == delivery::reliable ? proto::delivery::reliable_unordered : proto::delivery::unreliable;
    static consteval rpc route(std::uint8_t channel, priority pri = priority::normal) {
        return {.delivery = transport, .channel = channel, .pri = pri};
    }
};

using stream_key = hoshino::handle<struct stream_tag>;
template<class T, class Policy> struct [[=wire{}]] state_update {
    stream_key key;
    std::uint32_t sequence, tick;
    T value;
    static constexpr auto stream_delivery = Policy::transport;
};
// One recipient and projection per call. The caller selects visible records
// and sends the spans unreliably. Each key retains its own freshness check.
// Advance only after acceptance so a failed send leaves the unsent suffix.
template<class T, class Policy, class Send>
    requires (Policy::how == delivery::replaceable)
[[=hoshino::hot]] result<void> send_public_batches(
    std::span<const state_update<T,Policy>>& pending, Send send,
    std::size_t payload_bytes = 1024) noexcept {
    const auto width = payload_bytes / sizeof(state_update<T,Policy>);
    if (!width) return std::unexpected(error::message_too_large);
    while (!pending.empty()) {
        auto batch = pending.first(std::min(width, pending.size()));
        send(batch)??;
        pending = pending.subspan(batch.size());
    }
    return {};
}


// Ignore only the IEEE sign of zero. Never evaluate a NaN or rewrite wire bytes.
namespace detail {
template<class T> constexpr bool equivalent_fields(const T& a,const T& b) noexcept {
    if constexpr (std::is_floating_point_v<T>) {
        using U = std::conditional_t<sizeof(T)==4,std::uint32_t,std::uint64_t>;
        const auto x=std::bit_cast<U>(a), y=std::bit_cast<U>(b);
        return x==y || ((x|y)<<1)==0;
    } else if constexpr (std::is_array_v<T> || is_std_array(^^T)) {
        for (std::size_t i=0;i<std::size(a);++i)
            if (!equivalent_fields(a[i],b[i])) return false;
        return true;
    } else if constexpr (std::is_class_v<T>) {
        template for (constexpr auto f : std::meta::nonstatic_data_members_of(^^T,std::meta::access_context::unprivileged()))
            if (!equivalent_fields(a.[:f:],b.[:f:])) return false;
        return true;
    } else return a==b;
}
}
template<class T, class Policy> class stream_sender {
    struct empty {};
    [[no_unique_address]] std::conditional_t<Policy::compare,T,empty> previous_{};
    std::uint32_t serial_{}, last_tick_{};
    bool sent_{}, dirty_ = true, requested_{};
public:
    void mark() noexcept { dirty_ = true; }
    void request() noexcept { requested_ = true; }
    // On backpressure retain the mark, request, old comparison and sequence.
    template<class Send>
    [[=hoshino::hot]] result<bool> publish(stream_key key, std::uint32_t tick, const T& value,
                                           Send send, bool force = false) noexcept {
        bool due = force || requested_;
        if constexpr (Policy::when == trigger::direct) due = true;
        if constexpr (Policy::when == trigger::every_tick || Policy::when == trigger::periodic)
            due |= !sent_ || tick - last_tick_ >= Policy::period;
        if constexpr (Policy::when == trigger::changed) {
            due |= dirty_;
            if constexpr (Policy::compare) {
                if constexpr (Policy::zeros == zero_policy::equivalent)
                    due |= !detail::equivalent_fields(previous_,value);
                else due |= std::memcmp(&previous_, &value, sizeof(T)) != 0;
            }
        }
        if (!due) return false;
        const state_update<T,Policy> message{key, serial_ + 1, tick, value};
        send(message)??;
        if constexpr (Policy::compare) previous_ = value;
        ++serial_;
        last_tick_ = tick;
        sent_ = true;
        requested_ = dirty_ = false;
        return true;
    }
};

// One receiver per peer and logical stream. Bind a new generation only on
// authoritative creation. An old packet cannot resurrect a retired entity.
template<class T, class Policy, std::size_t Slots> class stream_receiver {
    struct cursor { std::uint32_t generation{}, sequence{}; bool bound{}, seen{}; };
    std::array<cursor,Slots> slots_{};
public:
    result<void> bind(stream_key key) noexcept {
        if (key.slot >= Slots) return std::unexpected(error::capacity_exhausted);
        auto& c = slots_[key.slot];
        if (!c.bound || c.generation != key.generation) c = {key.generation,0,true,false};
        return {};
    }
    void retire(stream_key key) noexcept {
        if (key.slot < Slots && slots_[key.slot].generation == key.generation) slots_[key.slot].bound = false;
    }
    template<class Apply> result<bool> accept(const state_update<T,Policy>& m, Apply apply) noexcept {
        if (m.key.slot >= Slots) return std::unexpected(error::malformed);
        auto& c = slots_[m.key.slot];
        if (!c.bound || c.generation != m.key.generation) return false;
        if (c.seen && !hoshino::seq_gt(m.sequence,c.sequence)) return false;
        apply(m)??;
        c.seen = true;
        c.sequence = m.sequence;
        return true;
    }
};

// Optional history for one recipient and key.
template<class T, class Policy, std::size_t N> class stream_history {
    static_assert(N > 0);
    using sample = state_update<T,Policy>;
    std::array<sample,N> samples_{};
    std::size_t next_{}, count_{};
public:
    const sample* recent(std::size_t age=0) const noexcept {
        return age<count_ ? &samples_[(next_+N-1-age)%N] : nullptr;
    }
    void clear() noexcept { next_=count_=0; }
    // Presentation only. Clamp outside retained samples. Blend receives the
    // integer numerator and denominator for the caller's interpolation policy.
    template<class Blend> std::optional<T> interpolate(std::uint32_t tick,Blend blend) const noexcept {
        auto after=recent();
        if(!after) return {};
        if(!hoshino::seq_gt(after->tick,tick)) return after->value;
        for(std::size_t i=1;i<count_;++i) {
            auto before=recent(i);
            if(before->tick==tick) return before->value;
            if(hoshino::seq_gt(tick,before->tick))
                return blend(before->value,after->value,tick-before->tick,after->tick-before->tick);
            after=before;
        }
        return after->value;
    }
    result<void> append(const sample& m) noexcept {
        if(auto last=recent(); last && (last->key!=m.key || !hoshino::seq_gt(m.sequence,last->sequence) ||
                                      (m.tick!=last->tick && !hoshino::seq_gt(m.tick,last->tick))))
            return std::unexpected(error::invalid_argument);
        samples_[next_]=m;
        next_=(next_+1)%N;
        count_=std::min(count_+1,N);
        return {};
    }
};

// Bind only the local seat. Remote entities use stream_history and never
// receive this input suffix. The authority acknowledges the last applied tick.
template<class Model,unsigned Window> class owner_prediction {
    static_assert(Window>0);
    consteval {
        std::meta::effects::require(^^Model::advance,hoshino::impure_effects,"predicted movement must be pure: ");
    }
    using state=typename Model::state;
    using input=typename Model::input;
    reconciler<input,Window> history_{};
    state current_{};
    stream_key key_{};
public:
    const state& current() const noexcept { return current_; }
    auto tick() const noexcept { return history_.head(); }
    result<void> bind(stream_key key,std::uint64_t tick,const state& s) noexcept {
        if(!key.generation) return std::unexpected(error::invalid_argument);
        key_=key;
        history_.reset(tick);
        current_=s;
        return {};
    }
    [[=hoshino::hot]] result<void> predict(const input& in) noexcept {
        if(!key_.generation || history_.head()==~std::uint64_t{}) return std::unexpected(error::invalid_argument);
        return history_.template predict<Model>(current_,in);
    }
    [[=hoshino::hot]] result<unsigned> reconcile(stream_key key,std::uint64_t tick,const state& s) noexcept {
        if(key!=key_ || !key.generation || tick<=history_.confirmed()) return std::unexpected(error::invalid_argument);
        return history_.template correct<Model>(tick,current_,s);
    }
};

// One reliable-ordered RPC lane per transfer. The receiver stages bytes in
// caller-owned storage and exposes them only after checking the whole digest.
struct [[=wire{}]] bulk_header {
    std::uint64_t transfer,digest;
    std::uint32_t total,offset;
};
static_assert(wire_type<bulk_header> && sizeof(bulk_header)==24);
template<unsigned Chunk=16384> class bulk_transfer {
    static_assert(Chunk && Chunk<=65535-sizeof(bulk_header));
public:
    using packet=var_bytes<Chunk+sizeof(bulk_header)>;
    class sender {
        std::span<const std::byte> data_;
        bulk_header h_{};
    public:
        result<void> start(std::uint64_t id,std::span<const std::byte> data) noexcept {
            if(!id || data.empty() || data.size()>0xffffffffu) return std::unexpected(error::invalid_argument);
            h_={id,hoshino::state_hash128(data).lo,unsigned(data.size()),0};
            data_=data;
            return {};
        }
        template<class Send> result<bool> pump(Send send) noexcept {
            if(h_.offset>=h_.total) return std::unexpected(error::invalid_argument);
            auto n=std::min(Chunk,h_.total-h_.offset);
            packet p{};
            p.length=sizeof(h_)+n;
            std::memcpy(p.bytes.data(),&h_,sizeof(h_));
            std::memcpy(p.bytes.data()+sizeof(h_),data_.data()+h_.offset,n);
            send(p)??;
            h_.offset+=n;
            return h_.offset==h_.total;
        }
    };
    class receiver {
        std::span<std::byte> data_;
        bulk_header h_{};
    public:
        result<void> start(std::uint64_t id,std::span<std::byte> scratch) noexcept {
            if(!id || scratch.empty()) return std::unexpected(error::invalid_argument);
            h_={id,0,0,0};
            data_=scratch;
            return {};
        }
        result<std::span<const std::byte>> accept(const packet& p) noexcept {
            if(p.length<=sizeof(h_) || p.length>p.bytes.size()) return std::unexpected(error::malformed);
            bulk_header h{};
            std::memcpy(&h,p.bytes.data(),sizeof(h));
            if(!h.transfer || h.transfer!=h_.transfer || h.offset!=h_.offset ||
               h.total>data_.size() || h.offset>=h.total ||
               (h.offset && (h_.total!=h.total || h_.digest!=h.digest)) ||
               p.length-sizeof(h)!=std::min(Chunk,h.total-h.offset)) return std::unexpected(error::malformed);
            auto n=p.length-sizeof(h);
            std::memcpy(data_.data()+h.offset,p.bytes.data()+sizeof(h),n);
            h_=h;
            h_.offset+=n;
            if(h_.offset<h.total) return std::span<const std::byte>{};
            auto result=data_.first(h.total);
            h_.transfer=0;
            if(hoshino::state_hash128(result).lo!=h.digest) return std::unexpected(error::malformed);
            return std::span<const std::byte>(result);
        }
    };
};

template<std::size_t N> class peer_set {
    std::inplace_vector<peer_id,N> ids_;
public:
    result<void> add(peer_id id) noexcept {
        if (std::ranges::contains(ids_, id)) return {};
        if (!ids_.try_push_back(id)) return std::unexpected(error::capacity_exhausted);
        return {};
    }
    // Keeps the remaining peers in insertion order.
    void remove(peer_id id) noexcept {
        if (auto it = std::ranges::find(ids_, id); it != ids_.end()) ids_.erase(it);
    }
    std::span<const peer_id> peers() const noexcept { return ids_; }
};

// SPSC. The consumer owns tick selection. It acknowledges only successful
// applications, so a rejected head cannot silently reorder durable commands.
template<class T, std::size_t Capacity> class command_queue {
    static_assert(Capacity && std::is_trivially_copyable_v<T>);
    struct entry { peer_id peer; T value; };
    hoshino::spsc<entry, Capacity> ring_;
    static_assert(decltype(ring_)::check_handoff());
public:
    [[=hoshino::hot]] result<void> push(peer_id peer, const T& value) noexcept {
        if (!ring_.push_one({peer,value})) return std::unexpected(error::capacity_exhausted);
        return {};
    }
    template<class Apply> [[=hoshino::hot]] result<unsigned> drain(std::uint32_t tick, Apply apply) noexcept {
        const auto pending = ring_.available();
        for (unsigned i = 0; i < pending; ++i) {
            entry e{};
            if (!ring_.peek(e)) return std::unexpected(error::invalid_argument);
            apply(tick, e.peer, std::as_const(e.value))??;
            ring_.drop();
        }
        return pending;
    }
};

struct request_cursor {
    std::uint64_t applied{};
    template<class Apply> result<bool> commit(std::uint64_t id, Apply apply) noexcept {
        if (id <= applied) return false;
        if (id != applied+1) return std::unexpected(error::invalid_argument);
        apply()??;
        applied = id;
        return true;
    }
};
}
