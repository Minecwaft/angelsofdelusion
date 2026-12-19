export module mojo.replay;
import std;
import hoshino;
import sunna;
import mojo.traffic;
import mojo.projection;
import mojo.online;
import mojo.input;
import mojo.coop;

namespace mojo::traffic {
namespace experiment {
using pair=std::array<G::input,2>;
constexpr unsigned ticks=900,window=8;
using tape=std::array<pair,ticks+1>;
enum class design { raw, packed, sparse, replay, hybrid, adaptive };
// Synthetic transport cost of one sequenced and encrypted data frame.
// Only the production --traffic trial actually executes the cryptography.
constexpr unsigned transport_bytes=sizeof(sunna::proto::datagram_header)+sunna::proto::seal_overhead+
    sunna::proto::frame_overhead(sunna::proto::delivery::sequenced,false);
struct packet {
    std::array<std::byte,sunna::proto::path_mtu> data{};
    unsigned used=transport_bytes;
    template<class T> void put(const T &v) {
        static_assert(std::is_trivially_copyable_v<T>);
        std::memcpy(data.data()+used,&v,sizeof v);used+=sizeof v;
    }
    void add(const G::input &i,bool golf) {used+=compact(i.pad,golf,data.data()+used);}
};
struct header {unsigned tick,base,generation,flags;};
static_assert(sizeof(header)==16);
constexpr unsigned checkpoint=1u<<16,digest=1u<<17,repair=1u<<18;
bool changed(const G::input &prior,const G::input &now) {
    auto held=G::continue_input(prior);
    return std::memcmp(&held,&now,sizeof now)!=0;
}
struct sample_set {
    unsigned up{},down{},requests{},frames{},full{},misses{},edges{},peak{},lag{},checks{},bad{},healed{};
    bool valid=true;
};
struct history {
    std::array<image,128> images{};
    std::array<unsigned,128> tags{};
    void save(const G::state &s,unsigned t) {tags[t%128]=t;layout::save(s,images[t%128]);}
    const image &at(unsigned t) const {return images[t%128];}
    bool has(unsigned t) const {return t && tags[t%128]==t;}
};
bool compare(std::string_view label,design model,sunna::link_profile link,bool golf,bool corrupt) {
    using enum design;
    bool driven=model==replay || model==hybrid || model==adaptive;
    sim::board b{}; b.stages.resize(campaign::boards);
    auto w=sim::start(b,golf?campaign::count:0);w.flow=sim::phase::playing;
    if(golf) w.golf.players=2;
    G::state s{};s.level=&b;s.begin(w,3);
    auto copy=s;
    auto authority=std::make_unique<history>(), receiver=std::make_unique<history>();
    image zero{},buf{};
    auto inputs=std::make_unique<tape>();
    std::array<unsigned,ticks+1> delivery{};
    sunna::memory_bus bus({.seed=211,.max_nodes=2,.link=link});
    auto host=*bus.attach(),guest=*bus.attach();
    sample_set r{};
    unsigned confirmed=0,acked=0,last_sent=0,last_request=0,newest=0,contiguous=0,receipt=0;
    bool need=false,force=false,injected=false;
    for(unsigned time=1;time<=ticks+120;++time) {
        auto t=std::min(time,ticks);
        auto &in=(*inputs)[t];
        if(time<=ticks) {
            auto mode=golf?workload::golf:t<=300?workload::idle:t<=600?workload::held:workload::move;
            for(unsigned i=0;i<2;++i) in[i]=sample({.mode=mode},t,i,s.generation);
            G::step(s,in,t);authority->save(s,t);
        }
        auto transmit=[&](packet &p,bool up) {
            auto &source=up?guest:host;
            auto &dest=up?host:guest;
            if(p.used>sunna::proto::max_datagram ||
                !source.send(dest.local_address(),{},std::span(p.data).first(p.used))) r.valid=false;
            if(up) {r.up+=p.used;++r.requests;}
            else {r.down+=p.used;++r.frames;}
        };
        // A-C carry eight samples, D-E carry changes within the outstanding
        // window and one anchor. Change-only silence never stands for release.
        auto &prev=(*inputs)[t-1];
        bool guest_edge=changed(prev[1],in[1]);
        if(!driven || guest_edge || need || time-last_request>=4) {
            packet p;
            header h{t,confirmed,in[1].generation,need?repair:0};
            p.put(h);
            auto first=t+1-std::min(t,window);
            if(model==adaptive) first=std::max(first,std::min(t,receipt+1));
            for(unsigned i=first;i<=t;++i) {
                auto &v=(*inputs)[i][1];
                if(driven && i!=first && !changed((*inputs)[i-1][1],v)) continue;
                h.flags|=1u<<(t-i);
                if(model==raw) p.put(v);else p.add(v,golf);
            }
            std::memcpy(p.data.data()+transport_bytes,&h,sizeof h);
            transmit(p,true);last_request=time;
        }
        bool edge=guest_edge || changed(prev[0],in[0]);
        bool send=driven?(edge || time-last_sent>=4 || t%30==0 || force):
            (model!=sparse || t%4==0 || force);
        if(send) {
            packet p;
            auto base=authority->has(acked) && !force?acked:0;
            bool snap=!driven || force || ((model==hybrid || model==adaptive) && t%60==0);
            header h{t,base,in[1].generation,(snap?checkpoint:0u)|(t%30==0?digest:0u)};
            p.put(h);
            if(model==adaptive) p.put(contiguous);
            if(h.flags&digest) p.put(hoshino::state_hash128(authority->at(t)));
            if(snap) {
                if(!base) ++r.full;
                for(auto &v:in) {if(model==raw) p.put(v);else p.add(v,golf);}
                auto n=hoshino::delta::sparse_encode(base?authority->at(base):zero,authority->at(t),std::span(p.data).subspan(p.used));
                if(!n) return false;
                p.used+=unsigned(*n);
            } else {
                auto first=t+1-std::min(t,window);
                for(unsigned i=first;i<=t;++i) for(unsigned j=0;j<2;++j) {
                    auto &v=(*inputs)[i][j];
                    if(i!=first && !changed((*inputs)[i-1][j],v)) continue;
                    h.flags|=1u<<(2*(t-i)+j);p.add(v,golf);
                }
                std::memcpy(p.data.data()+transport_bytes,&h,sizeof h);
            }
            transmit(p,false);last_sent=time;
        }
        bus.advance(sunna::usec{16667});
        // The bus delivers only packets produced above. No external parser or
        // new wire ABI is exposed by this test.
        auto read=[&](auto &endpoint,bool up) {
            endpoint.receive([&](const sunna::datagram_view &v) noexcept {
                auto bytes=v.bytes.subspan(transport_bytes);
                header h{};std::memcpy(&h,bytes.data(),sizeof h);bytes=bytes.subspan(sizeof h);
                unsigned stride=model==raw?sizeof(G::input):golf?6:9;
                auto take=[&] {
                    G::input x{};
                    if(model==raw) std::memcpy(&x,bytes.data(),sizeof x);
                    else x={expand(bytes.data(),golf),h.generation};
                    bytes=bytes.subspan(stride);return x;
                };
                if(up) {
                    if(h.tick>newest) {newest=h.tick;acked=h.base;force=h.flags&repair;}
                    G::input x{};
                    // The oldest selected bit always denotes an absolute sample.
                    auto oldest=std::bit_width(h.flags & 255u);
                    for(unsigned i=h.tick+1-oldest;i<=h.tick;++i) {
                        x=h.flags&(1u<<(h.tick-i))?take():G::continue_input(x);
                        if(std::memcmp(&x,&(*inputs)[i][1],sizeof x)) r.valid=false;
                        if(!delivery[i]) delivery[i]=time;
                    }
                    while(contiguous<ticks && delivery[contiguous+1]) ++contiguous;
                    return;
                }
                if(h.tick<=confirmed) return;
                if(model==adaptive) {
                    unsigned value{};
                    std::memcpy(&value,bytes.data(),sizeof value);bytes=bytes.subspan(sizeof value);
                    receipt=std::max(receipt,value);
                }
                hoshino::hash128 expected{};
                if(h.flags&digest) {
                    std::memcpy(&expected,bytes.data(),sizeof expected);bytes=bytes.subspan(sizeof expected);
                }
                auto next=copy;
                if(h.flags&checkpoint) {
                    for(unsigned i=0;i<2;++i) {
                        auto x=take();
                        if(std::memcmp(&x,&(*inputs)[h.tick][i],sizeof x)) r.valid=false;
                    }
                    if((h.base && !receiver->has(h.base)) ||
                       !hoshino::delta::sparse_decode(h.base?receiver->at(h.base):zero,bytes,buf)) {need=true;return;}
                    layout::load(next,buf);
                } else {
                    if(need || h.tick-confirmed>window) {need=true;return;}
                    pair x{};
                    for(unsigned i=h.tick+1-std::min(h.tick,window);i<=h.tick;++i) {
                        for(unsigned j=0;j<2;++j)
                            x[j]=h.flags&(1u<<(2*(h.tick-i)+j))?take():G::continue_input(x[j]);
                        if(i>confirmed) G::step(next,x,i);
                    }
                }
                if(corrupt && driven && !injected && h.tick>=330) {
                    ++next.world.tick;injected=true;
                }
                layout::save(next,buf);
                if((h.flags&digest) && hoshino::state_hash128(buf)!=expected) {
                    ++r.bad;need=true;return;
                }
                if(need && !h.base && (h.flags&checkpoint)) ++r.healed;
                need=false;copy=next;confirmed=h.tick;receiver->save(copy,confirmed);
                ++r.checks;
                if(buf!=authority->at(confirmed)) r.valid=false;
            },256);
        };
        read(host,true);read(guest,false);
        if(time<=ticks) {r.lag+=time-confirmed;r.peak=std::max(r.peak,time-confirmed);}
        if(time>=ticks && confirmed==ticks) break;
    }
    for(unsigned t=1;t<=ticks;++t) if(!delivery[t] || delivery[t]>t+2) {
        ++r.misses;
        if(changed((*inputs)[t-1][1],(*inputs)[t][1])) ++r.edges;
    }
    bool same=confirmed==ticks && receiver->at(ticks)==authority->at(ticks);
    std::println("{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{}",label,golf,
        "ABCDEF"[std::to_underlying(model)],r.up,r.down,r.requests,r.frames,r.full,r.misses,r.edges,
        double(r.lag)/ticks,r.peak,r.checks,r.bad,r.healed,same,r.valid);
    return r.valid && same && (!corrupt || !driven || (r.bad && r.healed));
}
}
}
export namespace mojo::traffic {
int replay_models() {
    using sunna::usec;
    std::println("link,golf,model,up,down,requests,frames,full,late,late_changes,lag,peak,checks,bad_hash,healed,converged,exact");
    bool ok=true;
    for(auto [label,p]:std::array<std::pair<std::string_view,sunna::link_profile>,5>{{
        {"clean",{}},{"wan",{.loss_ppm=50000,.latency=usec{12000},.jitter=usec{3000},.reorder_ppm=20000,.duplicate_ppm=10000}},
        {"burst",{.burst_enter_ppm=15000,.burst_exit_ppm=200000,.latency=usec{30000}}},
        {"long",{.latency=usec{65000},.jitter=usec{12000}}},{"diverge",{}}}}) {
        for(bool golf:{false,true}) for(unsigned i=0;i<6;++i)
            ok &= experiment::compare(label,experiment::design(i),p,golf,label=="diverge");
    }
    return ok?0:1;
}
}
