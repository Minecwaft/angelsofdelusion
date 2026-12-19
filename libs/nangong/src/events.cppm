export module nangong:events;
import std;
import hoshino;
import hoshino.settings;

namespace nangong {
inline auto failure(unsigned code) noexcept { return std::unexpected(hoshino::win32::last_error(code)); }
inline auto failure() noexcept { return std::unexpected(hoshino::win32::last_error()); }
}

export namespace nangong {
enum class kind : unsigned { mouse,key,button,axis,hat,arrival,removal,focus,resize,dpi,display,close,pointer,text,composition,move };
struct [[gnu::size_le(64)]] report {
    std::uint64_t time{},device{};
    kind type{};
    unsigned code{};
    int x{},y{},low{},high{};
    unsigned flags{},page{},usage{};
    // Optional source time in absolute QPC counts. Raw Input only timestamps capture.
    std::uint64_t source_time{};
};
// Non-owning. Shutdown unregisters callbacks before the bound object is destroyed.
struct [[=hoshino::interface_ref{"sink"}]] sink_protocol {
    void receive(const report &) noexcept;
};
// A connected device as Raw Input enumerates it (enumerate()); stable preferences match on it.
struct descriptor {
    std::uint64_t token{};
    unsigned type{},vendor{},product{},page{},usage{},buttons{};
    std::array<wchar_t,512> path{};
    std::array<wchar_t,128> serial{};
};
}

export namespace nangong {
enum class change { sample, unplug, blur, focus };
enum class error { full, devices_full, invalid_device, late, unordered, early, invalid_clock, discontinuity, busy, ambiguous, no_input, invalid_binding, invalid_settings };
struct [[gnu::size_le(64)]] event {
    std::uint64_t time{};
    unsigned slot{}, generation{}, buttons{};
    std::array<std::int16_t, 4> axes{};
    change kind{};
};
static_assert(alignof(event) <= 64);

constexpr std::uint8_t quantize(std::int16_t x) noexcept {
    return static_cast<std::uint8_t>((int(x) + 32768) / 256);
}
template <std::size_t Capacity, std::size_t Devices = 4> class timeline {
    static_assert(Capacity && Devices);
    std::array<event, Capacity> pending_{};
    std::array<event, Devices> state_{};
    std::array<std::array<std::int16_t,4>,Devices> physical{};
    std::array<std::array<unsigned,4>,Devices> neutral{};
    std::array<unsigned, Devices> blocked_{},blocked_axes_{};
    std::uint64_t frequency_, rate_, tick_{}, last_{};
    std::size_t head_{}, size_{};
    unsigned held_{};
    bool focused_ = true;

    // Inclusive upper boundary. Use wide intermediate products so long
    // sessions cannot overflow or accumulate rounding drift.
    constexpr bool due(std::uint64_t time, std::uint64_t tick) const noexcept {
        using wide = unsigned __int128;
        return wide(time) * rate_ <= wide(tick) * frequency_;
    }
    void apply(event e) noexcept {
        if (e.kind == change::blur || e.kind == change::focus) {
            focused_ = e.kind == change::focus;
            if (!focused_)
                for (auto &d : state_) {
                    blocked_[d.slot]|=d.buttons;
                    for(unsigned j=0;j<4;++j) if(std::abs(int(d.axes[j]))>int(neutral[d.slot][j])) blocked_axes_[d.slot]|=1u<<j;
                    d.buttons = 0;
                    d.axes = {};
                }
            return;
        }
        auto &d = state_[e.slot];
        if (e.generation < d.generation || (e.generation == d.generation && d.kind == change::unplug))
            return;
        auto& mask=blocked_[e.slot];
        auto& axes=blocked_axes_[e.slot];
        if(e.generation!=d.generation || e.kind==change::unplug) {mask=axes=0;physical[e.slot]={};}
        if(e.kind==change::unplug) {e.buttons=0;e.axes={};}
        mask=focused_?mask&e.buttons:e.buttons;
        e.buttons&=~mask;
        for(unsigned j=0;j<4;++j) {
            auto& prior=physical[e.slot][j];
            bool crossed=std::int64_t(prior)*e.axes[j]<0;
            prior=e.axes[j];
            if(std::abs(int(prior))<=int(neutral[e.slot][j]) || (focused_ && crossed)) axes&=~(1u<<j);
            else if(!focused_) axes|=1u<<j;
            if(axes&(1u<<j)) e.axes[j]=0;
        }
        d = e;
    }

  public:
    constexpr bool set_neutral(unsigned slot,unsigned axis,unsigned radius) noexcept {
        if(slot>=Devices || axis>=4 || radius>32767) return false;
        neutral[slot][axis]=radius;return true;
    }
    constexpr timeline(std::uint64_t frequency, std::uint64_t rate) noexcept : frequency_(frequency), rate_(rate) {}
    [[=hoshino::hot]] hoshino::result<void, error> push(event e) noexcept {
        if (!frequency_ || !rate_)
            return std::unexpected(error::invalid_clock);
        if ((e.kind == change::sample || e.kind == change::unplug) && (e.slot >= Devices || !e.generation))
            return std::unexpected(error::invalid_device);
        if (tick_ && due(e.time, tick_))
            return std::unexpected(error::late);
        if (e.time < last_)
            return std::unexpected(error::unordered);
        if (size_ == Capacity)
            return std::unexpected(error::full);
        pending_[(head_ + size_) % Capacity] = e;
        ++size_;
        last_ = e.time;
        return {};
    }
    template <class Packet>
    [[=hoshino::hot]]
    hoshino::result<Packet, error> next(std::uint64_t now) noexcept {
        static_assert(std::is_trivially_copyable_v<Packet>);
        if (!frequency_ || !rate_)
            return std::unexpected(error::invalid_clock);
        using wide = unsigned __int128;
        if (wide(now) * rate_ < wide(tick_ + 1) * frequency_)
            return std::unexpected(error::early);
        Packet out{};
        ++tick_;
        while (size_ && due(pending_[head_].time, tick_)) {
            apply(pending_[head_]);
            head_ = (head_ + 1) % Capacity;
            --size_;
            unsigned merged = 0;
            for (const auto &d : state_)
                merged |= d.buttons;
            out.pressed |= merged & ~held_;
            out.released |= held_ & ~merged;
            held_ = merged;
        }
        out.held = held_;
        // Lower numbered slots have precedence independently per stick.
        for (unsigned i = 0; i < 4; i += 2) {
            out.axes[i] = out.axes[i + 1] = 128;
            for (auto &d : state_)
                if (d.axes[i] || d.axes[i + 1]) {
                    out.axes[i] = quantize(d.axes[i]);
                    out.axes[i + 1] = quantize(d.axes[i + 1]);
                    break;
                }
        }
        return out;
    }
};
}

export namespace nangong {
using source=report;
using input_kind=kind;
template<class T> using result=hoshino::result<T,error>;
using device_id = hoshino::handle<struct device_tag>;
// Persist the preference separately from the current connection. A Windows
// path identifies a collection, but can follow a port to a replacement device.
struct preference {
    unsigned player{},device{},type{},vendor{},product{},page{},usage{};
    std::array<wchar_t,128> serial{};
    static preference remember(unsigned player,unsigned device,const descriptor& d) noexcept {
        return {player,device,d.type,d.vendor,d.product,d.page,d.usage,d.serial};
    }
    result<std::uint64_t> reconnect(std::span<const descriptor> connected) const noexcept {
        if(!serial[0]) return std::unexpected(error::ambiguous);
        std::optional<std::uint64_t> found;
        for(auto& d:connected) {
            if(type!=d.type || vendor!=d.vendor || product!=d.product || page!=d.page ||
               usage!=d.usage || serial!=d.serial) continue;
            if(found) return std::unexpected(error::ambiguous);
            found=d.token;
        }
        if(!found) return std::unexpected(error::invalid_device);
        return *found;
    }
};
using preference_settings=hoshino::settings<preference,2>;
struct [[gnu::size_le(64)]] observation {
    std::uint64_t time{},sequence{};
    device_id device{};
    input_kind type{};
    unsigned code{};
    int x{},y{},low{},high{};
    unsigned flags{};
    std::uint16_t page{},usage{};
    // time is elapsed capture QPC. Source time never controls gameplay.
    std::uint64_t source_time{};
    // Raw Input interleaves five down/up pairs below the wheel flags.
    static constexpr unsigned down_bits=0x155u, up_bits=down_bits<<1;
    constexpr unsigned mouse_down() const noexcept { return std::bit_compress(code,down_bits); }
    constexpr unsigned mouse_up() const noexcept { return std::bit_compress(code,up_bits); }
    constexpr std::optional<std::uint64_t> arrival_token() const noexcept {
        if(type!=input_kind::arrival) return {};
        return unsigned(x)|(std::uint64_t(unsigned(y))<<32);
    }
};
static_assert(alignof(observation)<=64);
enum class anomaly : unsigned {
    overflow [[=hoshino::trace_info{hoshino::trace_level::warning,"input queue exhausted"}]],
    unknown_device [[=hoshino::trace_info{hoshino::trace_level::warning,"unknown input device"}]],
    devices_full [[=hoshino::trace_info{hoshino::trace_level::warning,"input device table full"}]]
};
struct diagnostic { anomaly kind; std::uint64_t sequence; bool ui{}; };
struct diagnostics {
    std::uint64_t pending,peak,dropped,oldest_age,max_publication_delay,late;
    bool enabled,discontinuous;
    std::uint64_t source_regressions,max_source_delay,future_sources;
};

// Exactly one producer and one consumer per queue. An overflow latches a
// discontinuity until the consumer explicitly discards the old epoch.
template<std::size_t Capacity=16384> class events {
    static_assert(std::has_single_bit(Capacity),"event capacity must be a power of two");
    // Reserved at construction: the queue never grows.
    hoshino::memory::fixed_array<observation> storage{Capacity};
    // Tag in-flight writes so a consumer reset never admits a report
    // from before disable, even when the producer was preempted.
    hoshino::memory::fixed_array<std::uint64_t> epochs{Capacity};
    std::uint64_t sealed{},last{},late{};
    std::atomic<std::uint64_t> delay{},regressions{},age_peak{},future{};
    std::uint64_t source_last{};
    // Reserve the next interval before inspecting tail. A publisher already
    // inside the handoff invalidates this attempt, never a partial batch.
    std::atomic<std::uint64_t> floor{};
    std::atomic<bool> writing{};
    bool has_deadline{};
    alignas(64) std::atomic<std::uint64_t> tail{},peak{},lost{};
    alignas(64) std::atomic<std::uint64_t> head{},gate{}; // bit 0 disabled, bit 1 overflow
    static constexpr auto mask=Capacity-1;
public:
    std::uint64_t epoch_id() const noexcept {return gate.load(std::memory_order_acquire);}
    explicit events(bool enabled=true) : gate(enabled?0:1) {}
    [[=hoshino::hot]] bool push(observation e,std::uint64_t published=0,bool* first=nullptr,std::optional<std::uint64_t> capture_epoch={}) noexcept {
        if(first) *first=false;
        auto epoch=gate.load(std::memory_order_acquire);
        if(capture_epoch && *capture_epoch!=epoch) return true;
        if(epoch&1) return true;
        writing.store(true);
        defer { writing.store(false); };
        if(e.source_time) {
            if(e.source_time<source_last) ++regressions;
            source_last=e.source_time;
            if(e.source_time>e.time) ++future;
            else if(e.time-e.source_time>age_peak.load(std::memory_order_relaxed))
                age_peak.store(e.time-e.source_time,std::memory_order_relaxed);
        }
        if(published>e.time && published-e.time>delay.load(std::memory_order_relaxed))
            delay.store(published-e.time,std::memory_order_relaxed);
        auto t=tail.load(std::memory_order_relaxed),n=t-head.load(std::memory_order_acquire);
        if(n==Capacity || (epoch&2)) {
            if(!(epoch&2) && !gate.compare_exchange_strong(epoch,epoch|2)) return true;
            if(first) *first=!(epoch&2);
            lost.fetch_add(1,std::memory_order_release);
            return false;
        }
        // A callback preempted before entering this queue belongs to
        // the first still-open capture instant.
        e.time=std::max(e.time,floor.load());
        epochs[t&mask]=epoch;
        storage[t&mask]=e;
        if(n>=peak.load(std::memory_order_relaxed)) peak.store(n+1,std::memory_order_relaxed);
        tail.store(t+1,std::memory_order_release);
        return true;
    }
    struct batch {
        std::uint64_t pos,end,epoch,previous,until;
        unsigned count{};
    };
    result<batch> inspect(std::uint64_t until,bool closing=true) noexcept {
        if(closing) {
            if((has_deadline && until<=sealed) || until==~std::uint64_t{}) return std::unexpected(error::late);
            floor.store(std::max(floor.load(),until+1));
            if(writing.load()) return std::unexpected(error::busy);
        }
        batch b{head.load(),tail.load(),gate.load(),last,until};
        if(b.epoch&3) return std::unexpected(error::discontinuity);
        return b;
    }
    result<const observation*> peek(batch& b) noexcept {
        while(b.pos!=b.end && epochs[b.pos&mask]!=b.epoch) ++b.pos;
        if(b.pos==b.end) return nullptr;
        auto& e=storage[b.pos&mask];
        if(e.time<b.previous || (has_deadline && e.time<=sealed)) {
            ++late;
            return std::unexpected(e.time<b.previous?error::unordered:error::late);
        }
        return e.time<=b.until?&e:nullptr;
    }
    void advance(batch& b) const noexcept {
        b.previous=storage[b.pos&mask].time;++b.pos;++b.count;
    }
    bool current(const batch& b) const noexcept {return gate.load()==b.epoch;}
    void commit(const batch& b,bool closing=true) noexcept {
        head.store(b.pos,std::memory_order_release);last=b.previous;
        if(closing) {sealed=b.until;has_deadline=true;}
    }
    template<class Fn> [[=hoshino::hot]] result<unsigned> through(std::uint64_t until,Fn visit,bool closing=false) noexcept {
        auto b=inspect(until,closing)??;
        for(;;) {
            auto e=peek(b)??;
            if(!e) break;
            visit(*e)??;
            advance(b);
        }
        if(!current(b)) return std::unexpected(error::discontinuity);
        commit(b,closing);
        return b.count;
    }
    template<class Fn> result<unsigned> seal(std::uint64_t until,Fn visit) noexcept {
        return through(until,visit,true);
    }
    // Consumer thread only. Start a new epoch even if already enabled.
    void enable(bool on) noexcept {
        auto epoch=(gate.load()|3)+1;
        gate.store(epoch|1);
        has_deadline=false;last=0;floor.store(0);
        head.store(tail.load(std::memory_order_acquire),std::memory_order_release);
        if(on) gate.store(epoch);
    }
    void reset() noexcept {enable(true);}
    diagnostics stats(std::uint64_t now=0) const noexcept {
        auto h=head.load(),t=tail.load(),epoch=gate.load();
        // Overflow marks the same epoch. Keep its backlog visible until reset.
        while(h<t && epochs[h&mask]!=(epoch&~std::uint64_t{2})) ++h;
        auto age=h<t && now>storage[h&mask].time?now-storage[h&mask].time:0;
        return {t-h,peak.load(),lost.load(),age,delay.load(),late,!(epoch&1),bool(epoch&2),regressions.load(),age_peak.load(),future.load()};
    }

private:
    static void capture(events &q) noexcept { (void)q.push({}, 0, nullptr, q.epoch_id()); }
    static void consume(events &q) noexcept {
        (void)q.seal(42, [](const observation &) noexcept -> result<void> { return {}; });
        q.enable(true);
    }
public:
    static consteval bool check_handoff() {
        return hoshino::shared_access(^^capture, ^^consume,
            {^^events::storage, ^^events::epochs, ^^events::tail, ^^events::head,
             ^^events::gate, ^^events::floor, ^^events::writing},
            {^^events::tail, ^^events::writing, ^^events::source_last, ^^events::storage, ^^events::epochs},
            {^^events::head, ^^events::floor, ^^events::last, ^^events::sealed},
            {^^events::storage, ^^events::epochs});
    }
};
static_assert(events<8>::check_handoff());

// Stable stream identity breaks ties, then producer order within a stream.
// The visitor stages its own state until both queues can commit.
template<std::size_t A,std::size_t B,class Fn>
result<unsigned> merge(events<A>& native,events<B>& pads,std::uint64_t until,Fn visit) noexcept {
    auto a=native.inspect(until)??;
    auto b=pads.inspect(until)??;
    for(;;) {
        auto x=native.peek(a)??;
        auto y=pads.peek(b)??;
        if(!x && !y) break;
        if(!y || (x && x->time<=y->time)) {visit(0u,*x)??;native.advance(a);}
        else {visit(1u,*y)??;pads.advance(b);}
    }
    if(!native.current(a) || !pads.current(b)) return std::unexpected(error::discontinuity);
    native.commit(a);pads.commit(b);
    return a.count+b.count;
}

struct checkpoint {
    device_id device{};
    std::uint64_t sequence{};
    std::int64_t x{},y{};
    constexpr result<checkpoint> since(checkpoint prior) const noexcept {
        if(device!=prior.device || sequence<prior.sequence) return std::unexpected(error::discontinuity);
        return checkpoint{device,sequence,x-prior.x,y-prior.y};
    }
};
// Single writer, independent readers. Bounded retries avoid waiting for a
// preempted writer. A busy renderer may use its last coherent checkpoint.
class alignas(64) presentation {
    std::atomic<std::uint64_t> version{},sequence{};
    std::atomic<std::int64_t> x{},y{};
    std::atomic<device_id> device{};
    mutable std::atomic<std::uint64_t> retries{};
    static_assert(std::atomic<device_id>::is_always_lock_free);
public:
    [[=hoshino::hot]] inline void publish(checkpoint p) noexcept {
        // Single writer. If a reader observes a new payload word, this
        // release fence pairs with its acquire fence and forces the final
        // sequence check to observe at least the odd store.
        auto prior=version.load(std::memory_order_relaxed);
        version.store(prior+1,std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        device.store(p.device,std::memory_order_relaxed);
        x.store(p.x,std::memory_order_relaxed);y.store(p.y,std::memory_order_relaxed);
        sequence.store(p.sequence,std::memory_order_relaxed);
        version.store(prior+2,std::memory_order_release);
    }
    [[=hoshino::hot]] inline result<checkpoint> latest() const noexcept {
        for(unsigned i=0;i<3;++i) {
            auto a=version.load(std::memory_order_acquire);
            if(a&1) continue;
            checkpoint p{device.load(std::memory_order_relaxed),sequence.load(std::memory_order_relaxed),
                x.load(std::memory_order_relaxed),y.load(std::memory_order_relaxed)};
            std::atomic_thread_fence(std::memory_order_acquire);
            if(a==version.load(std::memory_order_relaxed)) return p;
        }
        retries.fetch_add(1,std::memory_order_relaxed);
        return std::unexpected(error::busy);
    }
    auto busy_reads() const noexcept {return retries.load(std::memory_order_relaxed);}
private:
    static void write_view(presentation &p) noexcept { p.publish({}); }
    static void read_view(presentation &p) noexcept { (void)p.latest(); }
public:
    static consteval bool check_handoff() {
        using p = presentation;
        return hoshino::shared_access(^^write_view, ^^read_view,
            {^^p::version, ^^p::sequence, ^^p::device, ^^p::x, ^^p::y},
            {^^p::version, ^^p::sequence, ^^p::device, ^^p::x, ^^p::y}, {^^p::retries});
    }
};
static_assert(presentation::check_handoff());

// Connected devices in a fixed hoshino::slot_pool: an arrival takes the lowest free slot with
// that slot's next generation, a removal publishes generation zero and frees the slot.
template<unsigned N=32> class devices {
    struct slot { std::uint64_t token{};checkpoint motion{}; };
    hoshino::slot_pool<slot,device_id::tag,N> slots;
    std::uint64_t sequence{};
    template<unsigned,unsigned> friend class input;
    device_id find(std::uint64_t token) const noexcept {
        for(unsigned i=0;i<N;++i)
            if(auto id=slots.at_slot(i); id && slots.get(id)->token==token) return id;
        return {};
    }
public:
    std::array<presentation,N> views{};
    std::uint64_t token(unsigned i) const noexcept {auto id=slots.at_slot(i);return id?slots.get(id)->token:0;}
    checkpoint motion(unsigned i) const noexcept {auto id=slots.at_slot(i);return id?slots.get(id)->motion:checkpoint{};}
    [[=hoshino::hot]] result<observation> ingest(source r) noexcept {
        auto id=find(r.device);
        if(!id) {
            if(r.type==kind::removal) return std::unexpected(error::invalid_device);
            auto fresh=slots.emplace();
            if(!fresh) return std::unexpected(error::devices_full);
            id=*fresh;
            *slots.get(id)={r.device,{id}};
        }
        auto& s=*slots.get(id);
        s.motion.sequence=++sequence;
        if(r.type==kind::mouse && !(r.flags&1)) {s.motion.x+=r.x;s.motion.y+=r.y;}
        auto view=s.motion;
        if(r.type==kind::removal) {
            view.device.generation=0;
            (void)slots.erase(id);
        }
        views[id.slot].publish(view);
        return observation{r.time,sequence,id,r.type,r.code,r.x,r.y,r.low,r.high,
            r.flags,std::uint16_t(r.page),std::uint16_t(r.usage),r.source_time};
    }
};
// Compass index of a HID hat switch: 0 is up, clockwise to 7 (up-left); -1 is centred or out of
// range. first and last are the report's logical range; a 4-way hat maps to the even indices.
constexpr int hat_direction(int value,int first,int last) noexcept {
    const auto ways=last>first?std::int64_t(last)-first+1:8;
    const auto i=std::int64_t(value)-first;
    if((ways!=4 && ways!=8) || i<0 || i>=ways) return -1;
    return int(i*(8/ways));
}
struct state {
    device_id id{};
    std::bitset<1024> keys{};
    std::bitset<512> buttons{};
    std::array<int,512> axes{};
    std::bitset<512> observed{};
    std::bitset<512> hats{};   // axes slots holding a hat_direction rather than an analog value
    std::int64_t wheel{},horizontal{};
    unsigned mouse{};
    inline bool apply(const observation& e) noexcept {
        if(!e.device.generation || (id.generation && id.slot!=e.device.slot) || id.generation>e.device.generation) return false;
        if(id!=e.device) { *this={};id=e.device; }
        if(e.type==kind::removal) { *this={};id={e.device.slot,hoshino::next_generation(e.device.generation)};return true; }
        if(e.type==kind::key && e.code<keys.size()) keys[e.code]=e.x!=0;
        if(e.type==kind::button && e.code<buttons.size()) buttons[e.code]=e.x!=0;
        // Hats store a compass index (see hat_direction), not the raw HID value.
        if((e.type==kind::axis || e.type==kind::hat) && e.code<axes.size()) {
            const bool hat=e.type==kind::hat;
            axes[e.code]=hat?hat_direction(e.x,e.low,e.high):e.x;
            observed[e.code]=true;
            hats[e.code]=hat;
        }
        if(e.type==kind::mouse) {
            mouse=(mouse|e.mouse_down())&~e.mouse_up();
            if(e.code&0x400) wheel+=e.low;
            if(e.code&0x800) horizontal+=e.low;
        }
        return true;
    }
};
// Baselines transfer once per enabled epoch. Only the owning consumer
// may read its snapshot or request a new epoch.
template<unsigned N> struct physical_baseline {
    std::array<state,N> controls{};
    std::array<checkpoint,N> motion{};
};
}
