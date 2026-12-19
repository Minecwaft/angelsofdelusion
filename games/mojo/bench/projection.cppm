export module mojo.projection;
import std;
import sunna;
import hoshino;
import mojo.assets;
import mojo.coop;
import mojo.input;
import mojo.online;
import mojo.traffic;

namespace mojo::traffic {
struct field {std::string_view name;std::size_t offset,size;};
consteval auto inventory() {
    using namespace std::meta;
    std::vector<field> fields;
    auto members=[&](info t,std::size_t base,std::string prefix) {
        for(auto m:nonstatic_data_members_of(t,access_context::unprivileged())) {
            auto start=base+offset_of(m).bytes, end=start+size_of(type_of(m));
            std::size_t first=layout::bytes,width=0;
            for(auto r:layout::runs) {
                auto a=std::max(start,r.src_offset),b=std::min(end,r.src_offset+r.size);
                if(a<b) {first=std::min(first,r.dst_offset+a-r.src_offset);width+=b-a;}
            }
            if(width) fields.push_back({std::define_static_string(prefix+std::string(identifier_of(m))),first,width});
        }
    };
    for(auto f:layout::fields) {
        auto name=identifier_of(f.member);
        auto base=offset_of(f.member).bytes;
        if(name=="world") members(^^sim::board_state,base,"world.");
        else if(name=="balls") for(unsigned i=0;i<sim::players;++i)
            members(^^sim::marble_state,base+i*sizeof(sim::marble_state),i?"p2.":"p1.");
        else fields.push_back({std::define_static_string(name),f.offset,f.size});
    }
    std::size_t end=0;
    for(auto f:fields) {
        if(f.offset!=end) throw "projected field gap or overlap";
        end+=f.size;
    }
    if(end!=layout::bytes) throw "incomplete reflected inventory";
    return std::define_static_array(fields);
}
constexpr auto fields=inventory();
struct counters {
    std::uint64_t changed{},dirty{};
};
struct corpus {
    std::array<counters,fields.size()> stats{};
    std::uint64_t values{},masks{},groups{},omitted{},different{},event_mismatches{},ticks{};
    std::array<std::vector<unsigned>,4> sizes;
    bool encode(const image &base,const image &current,unsigned kind) {
        std::array<std::byte,hoshino::delta::sparse_bound(layout::bytes)> buf{};
        image rebuilt{};
        auto n=hoshino::delta::sparse_encode(base,current,buf);
        if(!n || !hoshino::delta::sparse_decode(base,std::span(buf).first(*n),rebuilt) || rebuilt!=current) return false;
        sizes[kind].push_back(unsigned(*n+24+2*sizeof(G::input)));
        if(kind!=1) return true;
        unsigned payload=0,blocks=0;
        for(unsigned i=0;i<fields.size();++i) {
            auto f=fields[i];unsigned count=0;
            for(auto j=f.offset;j<f.offset+f.size;++j) count+=base[j]!=current[j];
            stats[i].changed+=count;stats[i].dirty+=count!=0;payload+=count;
        }
        for(unsigned i=0;i<current.size();i+=64)
            blocks+=std::memcmp(base.data()+i,current.data()+i,std::min<std::size_t>(64,current.size()-i))!=0;
        constexpr unsigned group_bytes=(layout::bytes+4095)/4096*8;
        if(*n!=payload+blocks*8+group_bytes) return false;
        values+=payload;masks+=blocks*8;groups+=group_bytes;++ticks;
        constexpr auto offset=layout::fields.back().offset;
        static_assert(std::meta::identifier_of(layout::fields.back().member)=="history");
        auto limit=hoshino::delta::sparse_encode(std::span(base).first(offset),std::span(current).first(offset),buf);
        if(!limit) return false;
        omitted+=*n-*limit;
        return true;
    }
    void report(std::string_view title) {
        for(unsigned i=0;i<fields.size();++i) {
            auto f=fields[i];auto c=stats[i];
            std::println("field,{},{},{},{},{},{},{}",title,f.name,f.offset,f.size,ticks,c.dirty,c.changed);
        }
        unsigned k=0;
        for(auto &v:sizes) {
            std::ranges::sort(v);
            std::println("message,{},{},{},{},{},{},{},{},{},{}",title,k++,v.size(),v.front(),v[v.size()/2],
                v[v.size()*95/100],v[v.size()*99/100],v.back(),std::accumulate(v.begin(),v.end(),0ull),
                std::ranges::count_if(v,[](auto n){return n>sunna::input_message_limit;}));
        }
        std::println("sum,{},{},{},{},{},{},{},{}",title,ticks,values,masks,groups,omitted,different,event_mismatches);
    }
};
}

export namespace mojo::traffic {
int projection() {
    auto src=assets::DiscAssetSource::open("games/mojo/rom/Mojo! (USA).cue");
    if(!src) {std::println("Cannot open the USA disc from the repository root");return 1;}
    auto board=sim::board::open(*src);
    if(!board) return 1;
    corpus campaign_run,golf_run;
    for(unsigned i=0;i<campaign::boards;++i) {
        bool golf=campaign::golf(i);
        auto &c=golf?golf_run:campaign_run;
        auto w=sim::start(*board,i);w.flow=sim::phase::playing;
        if(golf) w.golf.players=2;
        G::state s{};s.level=&*board;s.begin(w,3);
        auto replay=s;
        image zero{},check{};
        std::array<image,9> history{};
        layout::save(s,history[0]);
        if(!c.encode(zero,history[0],0)) return 1;
        for(unsigned t=1;t<=300;++t) {
            std::array<G::input,2> in{},decoded{};
            for(unsigned slot=0;slot<2;++slot) {
                auto &v=in[slot];
                if(golf) v=sample({.mode=workload::golf},t,slot,s.generation);
                else v={online::resolve({.axes={128,0,128,128}},float((t*7+slot*90)%360),true),s.generation};
                std::byte buf[9]{};
                compact(v.pad,golf,buf);
                decoded[slot]={expand(buf,golf),v.generation};
                if(std::memcmp(&v,&decoded[slot],sizeof v)) return 1;
                std::array<std::byte,compact_game::normal_bytes> tagged{};
                compact_game::write_wire(tagged,v,nullptr);
                if(!compact_game::read_wire(tagged,decoded[slot]) || !compact_game::valid_input(decoded[slot]) ||
                   std::memcmp(&v,&decoded[slot],sizeof v)) return 1;
            }
            G::step(s,in,t);G::step(replay,decoded,t);
            auto &now=history[t%9];
            layout::save(s,now);layout::save(replay,check);
            if(check!=now || s.events!=replay.events) return 1;
            // Is history necessary for the NEXT simulation step? Observe
            // every other byte and current event independently of the ring.
            auto stripped=s;stripped.history={};
            G::step(stripped,in,t+1);
            auto reference=s;G::step(reference,in,t+1);
            layout::save(stripped,check);
            image full{};layout::save(reference,full);
            c.different+=std::memcmp(check.data(),full.data(),fields.back().offset)!=0;
            c.event_mismatches+=stripped.events!=reference.events;
            if(!c.encode(history[(t-1)%9],now,1) || !c.encode(zero,now,3) ||
               (t>=8 && !c.encode(history[(t-8)%9],now,2))) return 1;
        }
    }
    campaign_run.report("campaign");golf_run.report("golf");
    return campaign_run.different || golf_run.different || campaign_run.event_mismatches || golf_run.event_mismatches;
}
}
