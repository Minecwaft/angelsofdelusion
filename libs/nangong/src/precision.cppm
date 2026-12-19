export module nangong:precision;
import std;
import hoshino;
import :events;

export namespace nangong {
struct [[=hoshino::packed{16, 4}]] action {
    unsigned ordinal{};
    std::uint16_t fraction{},control{};
    std::int32_t x{},y{};
    constexpr bool operator==(const action&) const=default;
};
static_assert(sizeof(action)==16);
template<unsigned Max> struct precise_packet {
    static_assert(Max>0 && Max<=65535,"sub-tick capacity out of range");
    unsigned held{},count{};
    std::int32_t x{},y{};
    std::array<action,Max> actions{};
    constexpr bool operator==(const precise_packet&) const=default;
    constexpr precise_packet held_only() const noexcept {return {held,0,x,y};}
    constexpr bool valid() const noexcept {
        if(count>Max) return false;
        for(unsigned i=0;i<count;++i)
            if(actions[i].ordinal!=i || (i && actions[i].fraction<actions[i-1].fraction) ||
               (actions[i].control&0x7fff)>=32) return false;
        auto bits=held;
        for(unsigned i=count;i>0;--i) {
            auto c=actions[i-1].control;
            auto bit=1u<<(c&0x7fff);
            if(bool(bits&bit)!=bool(c&0x8000)) return false;
            bits^=bit;
        }
        for(unsigned i=count;i<Max;++i) if(actions[i]!=action{}) return false;
        return true;
    }
};
template<unsigned Max> class precision {
    precise_packet<Max> packet{};
    std::uint64_t begin{},end{},last{};
public:
    result<void> open(std::uint64_t from,std::uint64_t through,unsigned held=0) noexcept {
        if(through<=from) return std::unexpected(error::invalid_clock);
        begin=last=from;end=through;packet={held};return {};
    }
    [[=hoshino::hot]] result<void> edge(std::uint64_t at,unsigned control,bool down,int x,int y) noexcept {
        if(!end || at<last || at>end || (begin && at==begin)) return std::unexpected(error::late);
        if(control>=32) return std::unexpected(error::invalid_binding);
        auto mask=1u<<control;
        if(bool(packet.held&mask)==down) return {};
        if(packet.count==Max) return std::unexpected(error::full);
        auto f=std::uint16_t(static_cast<unsigned __int128>(at-begin)*65535/(end-begin));
        packet.actions[packet.count]={packet.count,f,std::uint16_t(control|(down?0x8000:0)),x,y};
        ++packet.count;packet.held^=mask;last=at;return {};
    }
    precise_packet<Max> seal(int x,int y) noexcept {
        packet.x=x;packet.y=y;end=0;return packet;
    }
};
}

export namespace nangong {
template<unsigned Max,unsigned OverflowMax> struct packet_tiers {
    static_assert(Max>0 && OverflowMax>Max && OverflowMax<=65535);
    using normal=precise_packet<Max>;
    using overflow=precise_packet<OverflowMax>;
    using packet=std::variant<normal,overflow>;
    static_assert(std::is_trivially_destructible_v<packet>,"pointer_tick reuses packet storage with construct_at");
    // Fixed rollback slot. The wire codec reconstructs implicit ordinals.
    using input=std::array<unsigned,1+sizeof(overflow)/4>;
    static constexpr std::uint64_t input_contract=(7ull<<32)|(Max<<16)|OverflowMax;
    static constexpr unsigned wide_flag=1u<<31;
    static constexpr std::size_t normal_bytes=std::max(16+12*Max,24+8*Max);
    static constexpr std::size_t input_bytes(unsigned tag) noexcept {
        auto n=tag&~wide_flag;
        if(n>OverflowMax || tag==wide_flag) return 0;
        return !n?16:(tag&wide_flag)?16+12*n:24+8*n;
    }
    // Carry the previous tick boundary in each delta block so reordered
    // datagrams remain independently decodable. Escape to absolute aim
    // when history is unavailable or the delta cannot fit.
    static unsigned wire_tag(const input& in,const input* prior) noexcept {
        // Reject an out-of-range count first: with no prior, a corrupted in[2] (even with bit 31
        // set) would otherwise be returned as a wide tag.
        if(in[2]>OverflowMax) return ~0u;
        if(!prior && in[2]) return in[2]|wide_flag;
        for(unsigned i=0;i<in[2];++i) for(unsigned j=0;j<2;++j) {
            auto delta=std::int64_t(int(in[7+4*i+j]))-int((*prior)[3+j]);
            if(delta<-32768 || delta>32767) return in[2]|wide_flag;
        }
        return in[2];
    }
    static std::size_t input_bytes(const input& in,const input* prior=nullptr) noexcept {return input_bytes(wire_tag(in,prior));}
    static void write_wire(std::span<std::byte> dst,const input& in,const input* prior=nullptr) noexcept {
        auto tag=wire_tag(in,prior);
        if(!valid_input(in) || dst.size()!=input_bytes(tag)) return;
        auto put=[&](unsigned word) noexcept {std::memcpy(dst.data(),&word,4);dst=dst.subspan(4);};
        put(tag);put(in[1]);put(in[3]);put(in[4]);
        if(tag && !(tag&wide_flag)) {put((*prior)[3]);put((*prior)[4]);}
        for(unsigned i=0;i<in[2];++i) {
            put(in[6+4*i]);
            auto x=in[7+4*i],y=in[8+4*i];
            if(tag&wide_flag) {put(x);put(y);}
            else put(((x-(*prior)[3])&65535)|((y-(*prior)[4])<<16));
        }
    }
    static bool read_wire(std::span<const std::byte> src,input& in) noexcept {
        if(src.size()<16) return false;
        auto get=[&]() noexcept {unsigned word;std::memcpy(&word,src.data(),4);src=src.subspan(4);return word;};
        auto tag=get();
        if(input_bytes(tag)!=src.size()+4) return false;
        in={};in[2]=tag&~wide_flag;in[0]=in[2]>Max;
        in[1]=get();in[3]=get();in[4]=get();
        std::array<int,2> origin{};
        if(tag && !(tag&wide_flag)) origin={int(get()),int(get())};
        for(unsigned i=0;i<in[2];++i) {
            in[5+4*i]=i;in[6+4*i]=get();
            if(tag&wide_flag) {in[7+4*i]=get();in[8+4*i]=get();}
            else {
                auto packed=get();
                for(unsigned j=0;j<2;++j) {
                    auto coord=std::int64_t(origin[j])+std::int16_t(packed>>(16*j));
                    if(!std::in_range<int>(coord)) return false;
                    in[7+4*i+j]=unsigned(coord);
                }
            }
        }
        return valid_input(in);
    }
    static input encode(const packet& value) noexcept {
        input in{};
        in[0]=unsigned(value.index());
        match (value) {
            case {normal: const auto &p} => { std::memcpy(in.data()+1,&p,sizeof(p)); }
            case {overflow: const auto &p} => { std::memcpy(in.data()+1,&p,sizeof(p)); }
        }
        return in;
    }
    static overflow expand(const input& in) noexcept {
        overflow p{};
        std::memcpy(static_cast<void*>(&p),in.data()+1,sizeof p);
        return p;
    }
    static bool valid_input(const input& in) noexcept {
        auto p=expand(in);
        return in[0]==unsigned(p.count>Max) && p.valid();
    }
    static input continue_input(const input& in) noexcept {
        auto p=expand(in);
        return encode(normal{p.held,0,p.x,p.y});
    }
};
enum class overflow_policy { fail,held_only };
struct capacity_failure {unsigned tick{},required{};};
template<unsigned Max,unsigned OverflowMax=64> class pointer_tick {
    checkpoint cursor{};
    unsigned held{},blocked{};
    capacity_failure failure{};
    std::uint64_t gaps{};
public:
    using tiers=packet_tiers<Max,OverflowMax>;
    using normal=typename tiers::normal;
    using overflow=typename tiers::overflow;
    struct sample { typename tiers::packet packet;checkpoint incorporated;bool discontinuity{}; };
    capacity_failure last_failure() const noexcept {return failure;}
    auto discontinuities() const noexcept {return gaps;}
    void discard_and_rebase(checkpoint p,unsigned mouse) noexcept {++gaps;resume(p,mouse);}
    void rebase(checkpoint p,unsigned buttons=0) noexcept {cursor=p;held=buttons;blocked=0;}
    void suspend() noexcept {cursor={};held=blocked=0;}
    // Establish a fresh camera origin and quarantine physically held buttons.
    void resume(checkpoint p,unsigned mouse) noexcept {cursor=p;held=0;blocked=mouse&31;}
    template<class Aim,class Map>
    [[=hoshino::hot]] result<sample> collect(std::span<const observation> records,
            std::uint64_t begin,std::uint64_t end,Aim aim,Map map,unsigned tick=0,
            overflow_policy policy=overflow_policy::fail) noexcept {
        if(end<=begin) return std::unexpected(error::invalid_clock);
        typename tiers::packet frame{};
        unsigned buttons=held,count=0;
        auto next=cursor;
        auto suppressed=blocked;
        if(!next.device.generation) return std::unexpected(error::invalid_device);
        auto last=begin;
        for(auto& r:records) {
            if(r.device.slot!=next.device.slot) continue;
            if(next.device!=r.device || r.type==input_kind::removal) return std::unexpected(error::discontinuity);
            if(r.type!=input_kind::mouse) continue;
            if(r.flags&1) return std::unexpected(error::invalid_device);
            if(r.sequence<=next.sequence || r.time<last || (begin && r.time==begin) || r.time>end)
                return std::unexpected(error::late);
            last=r.time;next.sequence=r.sequence;
            next.x+=r.x;next.y+=r.y;
            for(unsigned flags=r.code&(observation::down_bits|observation::up_bits);flags;flags&=flags-1) {
                unsigned bit=std::countr_zero(flags);
                auto physical=1u<<(bit/2);
                if(suppressed&physical) {
                    if(bit&1) suppressed&=~physical;
                    continue;
                }
                auto control=map(bit/2);
                if(!control) continue;
                if(*control>=32) return std::unexpected(error::invalid_binding);
                auto mask=1u<<*control;
                bool down=!(bit&1);
                if(bool(buttons&mask)==down) continue;
                buttons^=mask;
                if(count==Max) {
                    // Copy the fixed prefix before replacing the variant. emplace
                    // returns through a throwing std::get in this libstdc++.
                    if (case {normal: auto small} = frame) {
                        std::construct_at(&frame,std::in_place_type<overflow>);
                        if (case {overflow: auto &large} = frame)
                            std::ranges::copy(small.actions,large.actions.begin());
                    }
                }
                if(count<OverflowMax) {
                    auto [x,y]=aim(next);
                    auto f=std::uint16_t(static_cast<unsigned __int128>(r.time-begin)*65535/(end-begin));
                    auto append=[&](auto& p) noexcept {
                        p.actions[count]={count,f,std::uint16_t(*control|(down?0x8000:0)),x,y};
                    };
                    match (frame) {
                        case {normal: auto &p} => { append(p); }
                        case {overflow: auto &p} => { append(p); }
                    }
                }
                ++count;
            }
        }
        auto [x,y]=aim(next);
        bool gap=count>OverflowMax;
        if(gap) {
            failure={tick,count};
            if(policy==overflow_policy::fail) return std::unexpected(error::full);
            std::construct_at(&frame);count=0;++gaps;
        }
        auto finish=[&](auto& p) noexcept {p.x=x;p.y=y;p.count=count;p.held=buttons;};
        match (frame) {
            case {normal: auto &p} => { finish(p); }
            case {overflow: auto &p} => { finish(p); }
        }
        cursor=next;held=buttons;blocked=suppressed;
        return sample{frame,next,gap};
    }
    // Scratch is reserved by the caller at startup. No partial consumption
    // or state publication if the packet or staging buffer is too small.
    template<std::size_t N,class Aim,class Map>
    [[=hoshino::hot]] result<sample> collect_queue(events<N>& q,std::span<observation,N> scratch,
            std::uint64_t begin,std::uint64_t end,Aim aim,Map map,unsigned tick,
            overflow_policy policy=overflow_policy::fail) noexcept {
        auto batch=q.inspect(end)??;
        for(;;) {
            auto e=q.peek(batch)??;
            if(!e) break;
            scratch[batch.count]=*e;
            q.advance(batch);
        }
        auto staged=*this;
        auto out=staged.collect(scratch.first(batch.count),begin,end,aim,map,tick,policy);
        if(!out) {failure=staged.failure;return std::unexpected(out.error());}
        if(!q.current(batch)) return std::unexpected(error::discontinuity);
        q.commit(batch);*this=staged;
        return out;
    }
};
}
