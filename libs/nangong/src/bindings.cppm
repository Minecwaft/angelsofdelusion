export module nangong:bindings;
import std;
import hoshino;
import hoshino.settings;
import :events;
import :precision;

export namespace nangong {
// Keeps hardware history independent of the filtered packet a title receives. A button belongs
// to the context (scene, page) that received its press, through its release: a context change
// or an input capture (a debug overlay) blocks every held button until it is released.
template <class Packet, std::equality_comparable Context> struct input_gate {
    using mask = decltype(Packet{}.held);
    mask physical{}, blocked{};
    Context context{};
    bool captured{};
    Packet route(Packet p, Context next, bool capture) noexcept {
        if (!(next == context) || capture != captured)
            blocked |= physical;
        context = next;
        captured = capture;
        physical = p.held;
        if (capture) blocked |= physical;
        p.held &= ~blocked;
        p.pressed &= ~blocked;
        p.released &= ~blocked;
        blocked &= physical;
        return capture ? Packet{} : p;
    }
};
enum class channel : unsigned { keyboard=1,pointer=2,controller=4 };
struct router {
    unsigned capture{};
    bool focused=true;
    bool accepts(channel c) const noexcept {return focused && !(capture&unsigned(c));}
    // The title releases affected logical controls immediately. Do not
    // synthesize a press when capture is returned to gameplay.
    unsigned route(bool focus,unsigned mask) noexcept {
        unsigned old=focused?capture:7;
        focused=focus;capture=mask&7;
        return (focus?capture:7)&~old;
    }
};
struct transform {
    int dead{},limit=32767,gain=1000;
    unsigned curve=1;
    constexpr int operator()(int v) const noexcept {
        if(dead<0 || limit<=dead) return 0;
        auto mag=std::clamp<std::int64_t>(v<0?-std::int64_t(v):v,dead,limit);
        auto x=(mag-dead)*32767/(limit-dead);
        if(curve==2) x=x*x/32767;
        return int(std::clamp<std::int64_t>((v<0?-x:x)*gain/1000,-32767,32767));
    }
};
enum class signal : std::uint8_t { key,button,mouse_button,axis,hat,motion,wheel };
struct calibration {
    int minimum=-32767,center=0,maximum=32767;
    unsigned inverted{};
    constexpr bool valid() const noexcept {
        return minimum<=center && center<maximum && inverted<=1;
    }
    constexpr int operator()(int raw) const noexcept {
        if(!valid()) return 0;
        std::int64_t v=std::clamp(raw,minimum,maximum);
        auto range=v<center?std::int64_t(center)-minimum:std::int64_t(maximum)-center;
        int scaled=int((v-center)*32767/range);
        return !inverted?scaled:minimum==center?32767-scaled:-scaled;
    }
};
enum class axis_role : unsigned { left_x,left_y,right_x,right_y,left_trigger,right_trigger,
    throttle,brake,clutch,steering,pitch,roll,yaw,travel };
struct axis_map {
    unsigned device{},index{};
    axis_role role{};
    calibration range{};
    unsigned neutral{};
    constexpr bool valid() const noexcept {return neutral<=32767 && device<32 && index<512 && role<=axis_role::travel && range.valid();}
    constexpr bool at_rest(int raw) const noexcept {
        return valid() && std::abs(range(raw))<=int(neutral);
    }
    result<int> read(const state& s,device_id assigned) const noexcept {
        if(!valid() || !assigned.generation || s.id!=assigned || !s.observed[index]) return std::unexpected(error::invalid_device);
        return range(s.axes[index]);
    }
};
using axis_settings=hoshino::settings<axis_map,3>;
struct vector2 { int x{},y{};constexpr bool operator==(const vector2&) const=default; };
constexpr vector2 pedals(int combined) noexcept {
    int v=std::clamp(combined,-32767,32767);
    return {std::max(v,0),std::max(-v,0)};
}
constexpr vector2 hat(int value,int first=0,unsigned ways=8) noexcept {
    constexpr vector2 compass[]={{0,1},{1,1},{1,0},{1,-1},{0,-1},{-1,-1},{-1,0},{-1,1}};
    auto i=std::int64_t(value)-first;
    if((ways!=4 && ways!=8) || i<0 || i>=ways) return {};
    return compass[i*(8/ways)];
}
inline result<vector2> radial(vector2 stick,int dead,int saturation=32767) noexcept {
    if(dead<0 || dead>=saturation || saturation>32767) return std::unexpected(error::invalid_binding);
    double x=stick.x,y=stick.y;
    auto length=std::sqrt(x*x+y*y);
    if(length<=dead) return vector2{};
    auto factor=std::min(1.,(length-dead)/(saturation-dead))*32767/length;
    return vector2{int(x*factor),int(y*factor)};
}
struct binding {
    std::uint16_t player{},context{},device{},code{},modifier=1024;
    std::uint8_t component{};
    signal type{};
    int threshold=1;
    transform scale{};
    std::int16_t release_threshold{};
    std::uint8_t shared{},calibrated{};
    calibration range{};
    std::uint16_t modifier_device=32,neutral{};
    constexpr void calibrate(const axis_map& axis) noexcept {
        calibrated=1;range=axis.range;neutral=std::uint16_t(axis.neutral);
    }
    constexpr unsigned modifier_slot() const noexcept {return modifier_device==32?device:modifier_device;}
    constexpr bool impulse() const noexcept { return type==signal::motion || type==signal::wheel; }
    constexpr bool valid() const noexcept {
        // A hat binding's code is the hat index plus 512 times its compass direction (0-7).
        auto count=type==signal::key?1024u:type==signal::mouse_button?5u:
            impulse()?2u:type==signal::hat?4096u:512u;
        return device<32 && component<=1 && modifier<=1024 && modifier_device<=32 && neutral<=32767 && type<=signal::wheel && code<count &&
            threshold>0 && threshold<=32767 && release_threshold>=0 && release_threshold<=threshold &&
            scale.dead>=0 && scale.limit>scale.dead && (scale.curve==1 || scale.curve==2) &&
            scale.gain && scale.gain>=-100000 && scale.gain<=100000 &&
            shared<=1 && calibrated<=1 && range.valid() && (!calibrated || type==signal::axis);
    }
};
struct logical {
    int x{},y{};
    bool held{},pressed{},released{},repeat{};
};
template<class Action,unsigned Capacity=128> class bindings {
    static constexpr auto names=std::define_static_array(std::meta::enumerators_of(^^Action));
    static_assert(names.size()>0);
    static_assert(names.size()<=65536);
    struct entry {binding map{};int value{};std::uint16_t action{};bool suppressed{},active{};};
    static_assert(sizeof(entry)<=64 && alignof(entry)<=64);
    std::array<entry,Capacity> entries{};
    std::array<int,Capacity> primary{},previous{};
    std::array<std::bitset<1024>,32> keys{},quarantined{};
    std::array<int,Capacity> digital{};
    using mask=hoshino::bitset<std::max(1u,Capacity)>;
    std::array<mask,32> dependencies{};
    mask impulses{};
    unsigned current_player{},current_context{},last_capture{};
    bool last_focus{};
    // Index preference slots, independent of which devices are currently assigned.
    void track(unsigned i,const binding &b,bool on) noexcept {
        dependencies[b.device].set(i,on);
        if(b.modifier<1024) dependencies[b.modifier_slot()].set(i,on);
        if(b.impulse()) impulses.set(i,on);
    }
    bool routed{};
    unsigned used{};
    std::array<device_id,32> assigned{};
    static constexpr unsigned index(Action action) noexcept {
        unsigned i=0;
        template for(constexpr auto e:names) {
            if(action==[:e:]) return i;
            ++i;
        }
        return i;
    }
    static constexpr channel category(signal t) noexcept {
        if(t==signal::key) return channel::keyboard;
        if(t==signal::mouse_button || t==signal::motion || t==signal::wheel) return channel::pointer;
        return channel::controller;
    }
public:
    static constexpr std::string_view name(Action a) noexcept {
        return hoshino::reflection::enum_name(a, {});
    }
    using persistence=hoshino::settings<binding,4>;
    // Device numbers in settings are player-local preferences, never OS slots.
    result<void> assign(unsigned preference,device_id id) noexcept {
        if(preference>=assigned.size() || !id.generation) return std::unexpected(error::invalid_device);
        for(unsigned i=0;i<assigned.size();++i)
            if(i!=preference && assigned[i].generation && assigned[i].slot==id.slot) detach(assigned[i]);
        if(assigned[preference]!=id) {
            if(assigned[preference].generation) detach(assigned[preference]);
            assigned[preference]=id;
        }
        return {};
    }
    void detach(device_id id) noexcept {
        if(!id.generation) return;
        for(unsigned slot=0;slot<assigned.size();++slot) if(assigned[slot]==id) {
            dependencies[slot].for_each([&](unsigned i) {
                auto &e=entries[i];
                e.value=primary[i]=previous[i]=0;e.suppressed=e.active=false;
            });
            assigned[slot]={};keys[slot].reset();quarantined[slot].reset();
        }
    }
    result<typename persistence::image> save(unsigned i) const noexcept {
        if(i>=used) return std::unexpected(error::invalid_binding);
        return persistence::save(entries[i].map);
    }
    result<unsigned> restore(Action a,std::span<const std::byte> bytes) noexcept {
        auto b=persistence::load(bytes);
        if(!b) return std::unexpected(error::invalid_settings);
        return bind(a,*b);
    }
    std::optional<unsigned> conflict(binding b,unsigned except=Capacity) const noexcept {
        for(unsigned i=0;i<used;++i) {
            auto& a=entries[i].map;
            if(i!=except && a.player==b.player && a.context==b.context && a.device==b.device &&
               a.type==b.type && a.code==b.code && a.modifier==b.modifier &&
               (a.modifier==1024 || a.modifier_slot()==b.modifier_slot()) && !(a.shared && b.shared)) return i;
        }
        return {};
    }
    result<binding> discover(const observation& e,unsigned player,unsigned context,
                             const state* before=nullptr,unsigned motion_min=3,unsigned axis_min=4096) const noexcept {
        auto it=std::ranges::find(assigned,e.device);
        if(!e.device.generation || it==assigned.end()) return std::unexpected(error::invalid_device);
        if(player>65535 || context>65535 || e.code>65535) return std::unexpected(error::invalid_binding);
        binding b{std::uint16_t(player),std::uint16_t(context),std::uint16_t(it-assigned.begin()),std::uint16_t(e.code)};
        auto prior=before && before->id==e.device?before:nullptr;
        auto skip=std::unexpected(error::no_input);
        switch(e.type) {
        case kind::key:case kind::button:
            if(e.type==kind::button) b.type=signal::button;
            if(!b.valid() || (e.x!=0 && e.x!=1)) return std::unexpected(error::invalid_binding);
            if(!e.x || (prior && (e.type==kind::key?prior->keys[e.code]:prior->buttons[e.code]))) return skip;
            break;
        case kind::hat: {
            b.type=signal::hat;
            if(e.code>=512 || e.high<e.low) return std::unexpected(error::invalid_binding);
            const auto direction=hat_direction(e.x,e.low,e.high);
            if(direction<0 || (prior && prior->observed[e.code] && prior->axes[e.code]==direction)) return skip;
            b.code=std::uint16_t(e.code+512*direction);
            break;
        }
        case kind::axis: {
            b.type=signal::axis;
            if(!b.valid() || e.high<e.low) return std::unexpected(error::invalid_binding);
            if(!prior || !prior->observed[e.code]) return skip;
            auto delta=std::abs(std::int64_t(e.x)-prior->axes[e.code]);
            if(e.high>e.low) {
                if(e.x<e.low || e.x>e.high) return std::unexpected(error::invalid_binding);
                delta=delta*65535/(std::int64_t(e.high)-e.low);
            }
            if(!delta || delta<axis_min) return skip;
            break;
        }
        case kind::mouse: {
            unsigned down=e.mouse_down() & ~(prior ? prior->mouse : 0u);
            if(down) {b.type=signal::mouse_button;b.code=std::countr_zero(down);}
            else if((e.code&0xc00) && e.low) {b.type=signal::wheel;b.code=bool(e.code&0x800);}
            else {
                auto x=std::abs(std::int64_t(e.x)),y=std::abs(std::int64_t(e.y));
                if((e.flags&1) || (!x && !y) || std::max(x,y)<motion_min) return skip;
                b.type=signal::motion;b.code=y>x;
            }
            break;
        }
        default:return skip;
        }
        if(!b.valid()) return std::unexpected(error::invalid_binding);
        return b;
    }
    result<unsigned> bind(Action action,binding b) noexcept {
        if(used==Capacity) return std::unexpected(error::full);
        return rebind(used,action,b);
    }
    result<unsigned> rebind(unsigned i,Action a,binding b) noexcept {
        auto id=index(a);
        if(i>used || i>=Capacity || id==names.size() || !b.valid() || conflict(b,i)) return std::unexpected(error::invalid_binding);
        // A travel axis and a digital keyboard can report the same physical
        // stroke. Require explicit sharing before permitting both on one action.
        for(unsigned j=0;j<used;++j) {
            const auto& other=entries[j];
            const auto& m=other.map;
            if(i!=j && id==other.action && b.player==m.player && b.context==m.context &&
               !(b.shared && m.shared) && ((b.type==signal::axis && m.type==signal::key) ||
               (m.type==signal::axis && b.type==signal::key))) return std::unexpected(error::ambiguous);
        }
        if(i==used) ++used;
        else track(i,entries[i].map,false);
        track(i,b,true);
        entries[i]={b,0,std::uint16_t(id)};primary[i]=previous[i]=0;
        digital[i]=b.scale(32767);
        return i;
    }
    // One instance per player/context. Re-evaluate on each transition to
    // preserve taps, even when the next simulation tick is far away.
    void update(const state& s,const router& route,unsigned player,unsigned context,
                int dx=0,int dy=0,int vertical=0,int horizontal=0) noexcept {
        if(!s.id.generation) return;
        if(routed && (current_player!=player || current_context!=context)) release(7);
        bool all=!routed || current_player!=player || current_context!=context ||
            last_capture!=route.capture || last_focus!=route.focused;
        last_capture=route.capture;last_focus=route.focused;
        current_player=player;current_context=context;routed=true;
        // Motion and wheel impulses expire even on another device's update.
        auto affected=impulses;
        for(unsigned i=0;i<assigned.size();++i) {
            auto d=assigned[i];
            if(!d.generation || d.slot!=s.id.slot) continue;
            if(d.generation<s.id.generation) detach(d);
            else if(d==s.id) {
                keys[i]=s.keys;quarantined[i]&=s.keys;
                if(!route.accepts(channel::keyboard)) quarantined[i]|=s.keys;
                affected=affected|dependencies[i];
            }
            break;
        }
        auto evaluate=[&](unsigned i) noexcept {
            auto& [b,value,id,suppressed,active]=entries[i];
            bool own=assigned[b.device]==s.id;
            bool impulse=b.impulse();
            bool allowed=route.accepts(category(b.type)) && b.player==player && b.context==context;
            auto m=b.modifier_slot();
            bool chord=b.modifier==1024 || (route.accepts(channel::keyboard) && keys[m][b.modifier] && !quarantined[m][b.modifier]);
            value=0;
            if(!own) {
                if(!allowed && active && !impulse) suppressed=true;
                if(!impulse && allowed && chord && !suppressed) value=primary[i];
                return;
            }
            int v=0;
            switch(b.type) {
            case signal::key:v=s.keys[b.code]?32767:0;break;
            case signal::button:v=s.buttons[b.code]?32767:0;break;
            case signal::mouse_button:v=(s.mouse&(1u<<b.code))?32767:0;break;
            case signal::axis:v=s.axes[b.code];break;
            case signal::hat: {
                // Cardinals also fire on the adjacent diagonals, as on a d-pad.
                const int want=b.code/512,at=s.axes[b.code%512];
                v=at>=0 && (at==want || (want%2==0 && (at==(want+1)%8 || at==(want+7)%8)))?32767:0;
                break;
            }
            case signal::motion:v=b.code?dy:dx;break;
            case signal::wheel:v=b.code?horizontal:vertical;break;
            }
            if((b.type==signal::axis || b.type==signal::hat) && !s.observed[b.code%512]) return;
            int sample=b.calibrated?b.range(v):v;
            int scaled=b.type<=signal::mouse_button || b.type==signal::hat?(v?digital[i]:0):b.scale(sample);
            primary[i]=scaled;
            active=std::abs(scaled)>=(active && b.release_threshold?b.release_threshold:b.threshold);
            bool axis=b.type==signal::axis;
            bool resting=axis?std::abs(std::int64_t(sample))<=std::max(int(b.neutral),b.scale.dead):!active;
            if(resting || (allowed && axis && std::int64_t(previous[i])*sample<0)) suppressed=false;
            else if(!allowed && !impulse) suppressed=true;
            previous[i]=sample;
            if(allowed && !suppressed && chord) value=scaled;
        };
        if(all) for(unsigned i=0;i<used;++i) evaluate(i);
        else affected.for_each(evaluate);
    }
    void baseline(const state& s,unsigned player,unsigned context) noexcept {
        update(s,router{7,false},player,context);
    }
    void release(unsigned channels) noexcept {
        if(channels&unsigned(channel::keyboard))
            for(unsigned i=0;i<keys.size();++i) quarantined[i]|=keys[i];
        for(auto& e:std::span{entries}.first(used)) {
            if(!(channels&unsigned(category(e.map.type)))) {
                if(e.map.modifier<1024 && (channels&unsigned(channel::keyboard))) e.value=0;
                continue;
            }
            if(e.active && !e.map.impulse()) e.suppressed=true;
            e.value=0;
        }
    }
    logical read(Action a,bool previously_held=false,bool repeat=false) const noexcept {
        logical out{};
        std::int64_t x=0,y=0;
        auto id=index(a);
        for(unsigned i=0;i<used;++i) if(entries[i].action==id) {
            auto& e=entries[i];
            (e.map.component?y:x)+=e.value;
            out.held|=e.active && e.value!=0;
        }
        out.x=int(std::clamp<std::int64_t>(x,-32767,32767));
        out.y=int(std::clamp<std::int64_t>(y,-32767,32767));
        out.pressed=out.held && !previously_held;
        out.released=!out.held && previously_held;
        out.repeat=repeat && previously_held && out.held;
        return out;
    }
};
}

export namespace nangong {
// Window pump only. Consume committed UTF-8 independently of the current
// IME preedit. Negative composition indices cancel or signal truncation.
template<unsigned Capacity=2048> class text_input {
    std::array<char,Capacity> committed{},preedit{};
    unsigned used{},editing{},next{},length{},lead{};
    static result<void> append(std::array<char,Capacity>& dst,unsigned& pos,unsigned c) noexcept {
        if(c>0x10ffff || (c>=0xd800 && c<=0xdfff)) return std::unexpected(error::discontinuity);
        unsigned n=c<128?1:c<2048?2:c<65536?3:4;
        if(pos+n>Capacity) return std::unexpected(error::full);
        for(unsigned i=n-1;i>0;--i) {dst[pos+i]=char(0x80|(c&63));c>>=6;}
        dst[pos]=char((n==1?0:n==2?0xc0:n==3?0xe0:0xf0)|c);
        pos+=n;return {};
    }
public:
    std::string_view text() const noexcept {return {committed.data(),used};}
    std::string_view composition() const noexcept {return {preedit.data(),next==length?editing:0};}
    void consume() noexcept {used=0;}
    result<void> apply(source r) noexcept {
        if(r.type==input_kind::text) return append(committed,used,r.x);
        if((r.type==input_kind::focus && !r.x) || r.type==input_kind::close || (r.type==input_kind::resize && (!r.x || !r.y))) {editing=lead=length=next=0;return {};}
        if(r.type!=input_kind::composition) return {};
        if(r.x<=0) {
            editing=lead=length=next=0;
            if(r.x< -1 || r.y<0) return std::unexpected(error::full);
            length=r.y;return {};
        }
        if(unsigned(r.x)!=next+1 || unsigned(r.x)>length) return std::unexpected(error::discontinuity);
        unsigned c=r.y;
        if(lead) {
            if(c<0xdc00 || c>0xdfff) return std::unexpected(error::discontinuity);
            c=65536+((lead-0xd800)<<10)+c-0xdc00;
        } else if(c>=0xd800 && c<=0xdbff && unsigned(r.x)<length) {
            lead=c;++next;return {};
        }
        append(preedit,editing,c)??;
        lead=0;++next;return {};
    }
};
struct sampling_clock {
    std::uint64_t frequency;
    // Local session timestamps and capture use the same epoch. Never derive
    // a client's sampling deadline from its server-relative tick number.
    constexpr result<std::uint64_t> deadline(std::chrono::microseconds elapsed) const noexcept {
        if(!frequency || elapsed.count()<0) return std::unexpected(error::invalid_clock);
        auto q=static_cast<unsigned __int128>(elapsed.count())*frequency/1000000;
        if(q>std::numeric_limits<std::uint64_t>::max()) return std::unexpected(error::invalid_clock);
        return std::uint64_t(q);
    }
};
}

export namespace nangong {
enum class opposing { neutral,first,last,negative,positive };
constexpr int direction(opposing policy,std::uint64_t negative,std::uint64_t positive) noexcept {
    if(!negative || !positive) return int(bool(positive))-int(bool(negative));
    if(policy==opposing::negative) return -1;
    if(policy==opposing::positive) return 1;
    if(policy==opposing::neutral || positive==negative) return 0;
    return (positive<negative)==(policy==opposing::first)?1:-1;
}
struct transition {
    unsigned control{};
    bool down{};
    constexpr bool operator==(const transition&) const=default;
};
// Store with the simulation. Time is tick * 65536 + fraction. Ordinal
// within each immutable packet breaks ties without a hardware clock.
template<unsigned N> struct action_history {
    static_assert(N);
    struct edge {std::uint64_t time{};transition change{};};
    std::array<edge,N> ring{};
    std::array<std::uint64_t,32> held_since{},sequence{};
    std::uint64_t total{},last_tick{};
    unsigned held{};
    bool started{};
    template<unsigned M> constexpr result<void> append(unsigned tick,const precise_packet<M>& p) noexcept {
        if((started && tick<=last_tick) || !p.valid()) return std::unexpected(error::unordered);
        auto bits=held;
        for(unsigned i=0;i<p.count;++i) bits^=1u<<(p.actions[i].control&31);
        if(bits!=p.held) return std::unexpected(error::discontinuity);
        for(unsigned i=0;i<p.count;++i) {
            auto a=p.actions[i];
            auto time=(std::uint64_t(tick)<<16)+a.fraction;
            unsigned id=a.control&31;
            bool down=a.control&0x8000;
            ring[total%N]={time,{id,down}};
            ++total;
            sequence[id]=down?total:0;held_since[id]=time;
        }
        held=bits;started=true;last_tick=tick;
        return {};
    }
    // Call only for an explicitly marked gap. Old sequences must never
    // combine with new edges into a chord or command.
    constexpr void rebase(unsigned tick,unsigned buttons) noexcept {
        *this={};started=true;last_tick=tick;held=buttons;
    }
    constexpr bool chord(unsigned mask,std::uint64_t window) const noexcept {
        if(!mask || (held&mask)!=mask) return false;
        std::uint64_t lo=~0ull,hi=0;
        for(;mask;mask&=mask-1) {
            if(!sequence[std::countr_zero(mask)]) return false;
            auto time=held_since[std::countr_zero(mask)];
            lo=std::min(lo,time);hi=std::max(hi,time);
        }
        return hi-lo<=window;
    }
    constexpr bool ends_with(std::span<const transition> pattern,std::uint64_t now,std::uint64_t window) const noexcept {
        if(pattern.empty() || pattern.size()>N || pattern.size()>total) return false;
        auto begin=total-pattern.size();
        if(now<ring[(total-1)%N].time || now-ring[begin%N].time>window) return false;
        for(unsigned i=0;i<pattern.size();++i) if(ring[(begin+i)%N].change!=pattern[i]) return false;
        return true;
    }
};
}
