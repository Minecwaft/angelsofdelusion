export module mojo.routes;
import std;
import madi.bench;
import sunna;
import sunna_fixture.meter;
import mojo.traffic;
import mojo.coop;
import mojo.input;

namespace mojo::traffic {
constexpr sunna::link_profile wan{.loss_ppm=50000,.latency=sunna::usec{12000},.jitter=sunna::usec{3000},
    .reorder_ppm=20000,.duplicate_ppm=10000};
// Units and directions are declared once. The printer runs after counting.
struct row {
    std::string_view scenario;
    unsigned interval,depth,node;
    std::string_view dir;
    unsigned ticks;
    std::uint64_t attempts,packets,received,bytes,delivered,headers,seals,data,control,setup,ack,ping;
    unsigned largest,p50,p95,p99,peak;
    std::ptrdiff_t silent;
    std::uint64_t retries,missing,snapshots,full,app,server_bad,guest_bad,confirmed,max_lag,replay,
        lost,duplicates,queue,partition,mtu;
    bool ok;
    std::uint64_t checks,server_errors,guest_errors,messages,enqueued,redundant,recovery,framing,rpc,allocations;
    double bytes_per_tick,bytes_per_second,packets_per_second;
    std::uint64_t ipv4,ipv6,superseded;
    std::int64_t data_minus_queued;
    unsigned lead,gap_ms,p95_lag,p99_lag,wrong_input,missed_presses;
    std::string_view applied_hash;
};
void csv(const row *r=nullptr) {
    std::string line;
    template for(constexpr auto m:std::define_static_array(std::meta::nonstatic_data_members_of(
        ^^row,std::meta::access_context::unprivileged()))) {
        if(!line.empty()) line+=',';
        if(r) std::format_to(std::back_inserter(line),"{}",r->[:m:]);
        else line+=std::meta::identifier_of(m);
    }
    std::println("{}",line);
}
template<class Game=G> bool route(std::string_view label,const trial &q,const sim::board &b) {
    std::vector<unsigned> bins(q.ticks*4);
    auto r=measure(q,b,bins,std::same_as<Game,compact_game>);
    auto digest=std::format("{:016x}{:016x}",r.applied.hi,r.applied.lo);
    for(unsigned n:{1,2}) for(bool up:{true,false}) {
        auto &c=r.traffic.route[up?n:0][up?0:n];
        auto a=c.per_tick;
        std::ranges::sort(a);
        auto pct=[&](unsigned p) {return a[a.size()*p/100];};
        auto &peer=r.peer[!up];
        auto &m=r.app[up?n:0][up?0:n];
        auto rpc=n==2?(up?r.rpc_up:r.rpc_down):0;
        auto per_tick=double(c.bytes)/q.ticks;
        row record{
            label,q.interval,q.depth,n,up?"up":"down",q.ticks,c.attempts,c.accepted,c.received,
            c.bytes,c.delivered,c.headers,c.seals,c.data,c.control,c.handshake,c.acks,c.probes,c.largest,
            pct(50),pct(95),pct(99),a.back(),std::ranges::count(a,0u),n==2?peer.retransmits:0,
            r.server.inputs_missing,r.server.snapshots_sent,r.server.full_snapshots,r.server.snapshot_bytes,
            r.server.malformed,r.guest.malformed,r.confirmed,r.max_lag,r.guest.resimulated_ticks,
            r.bus.lost,r.bus.duplicated,r.bus.queue_drops,r.bus.partition_drops,r.bus.mtu_drops,r.ok,r.checks,
            r.server.send_errors,r.guest.send_errors,m.count,m.bytes,m.redundant,m.recovery,m.framing,
            rpc,r.cost.allocations,per_tick,per_tick*60,60.*c.accepted/q.ticks,
            c.bytes+c.accepted*28,c.bytes+c.accepted*48,n==2?peer.superseded_snapshots:0,
            std::int64_t(c.data)-std::int64_t(m.bytes+m.framing+rpc),
            q.lead,q.gap_ms,r.p95_lag,r.p99_lag,r.wrong_input,r.missed_presses,digest};
        csv(&record);
    }
    return r.ok;
}
}
export namespace mojo::traffic {
// Keep timing out of the reproducible traffic ledger. Reuse the running
// scope so setup, stats sorting and CSV output stay outside each sample.
int traffic_cost() {
    sim::board b{};b.stages.resize(campaign::boards);
    std::println("pair,bytes,ns,cycles,switches,allocations,frees");
    for(unsigned pair=0;pair<=31;++pair) {
        trial q{.ticks=1200,.link=wan};
        auto a=measure(q,b,{},pair%2),z=measure(q,b,{},!(pair%2));
        if(!a.ok || !z.ok || a.applied!=z.applied || a.hash!=z.hash || a.confirmed!=z.confirmed ||
           a.guest.resimulated_ticks!=z.guest.resimulated_ticks) return 1;
        if(pair) for(auto r:{&a,&z}) {
            auto c=r->cost;
            std::println("{},{},{},{},{},{},{}",pair,((r==&a)==bool(pair%2))?compact_game::normal_bytes:sizeof(G::input),
                c.ns,c.thread_cycles,c.context_switches,c.allocations,c.frees);
        }
    }
    return 0;
}
int routes() {
    using sunna::usec;
    using enum workload;
    sim::board b{};b.stages.resize(campaign::boards);
    csv();
    bool ok=true;
    for(auto [label,mode]:{std::pair{"idle",idle},{"held",held},{"move",move},{"golf",golf},{"stall",stall},{"rpc",decisions}})
        ok &= route(label,{.mode=mode},b);
    for(unsigned bit:{pc::left,pc::right,pc::scorecard}) for(auto mode:{buttons,local_buttons})
        ok &= route(std::format("{}-{}",mode==buttons?"pad":"shared",bit),{.mode=mode,.ticks=240,.button=bit},b);
    for(auto [label,p]:std::array<std::pair<std::string_view,sunna::link_profile>,6>{{
        {"clean",{}},{"wan",wan},{"burst",{.burst_enter_ppm=15000,.burst_exit_ppm=200000,.latency=usec{30000}}},
        {"long",{.latency=usec{65000},.jitter=usec{12000}}},
        {"limit",{.bytes_per_second=18000,.queue_bytes=2048}},{"mtu",{.mtu=600}}}}) {
        ok &= route<compact_game>(std::format("compact-{}",label),{move,1200,1,8,p},b);
        for(unsigned period:{1,2,3,4,6,10,15,30,60}) for(unsigned depth:{1,2,4,8})
            ok &= route(label,{move,1200,period,depth,p},b);
    }
    ok &= route<compact_game>("compact-golf",{golf,600},b);
    ok &= route<compact_game>("compact-buttons",{buttons,240},b);
    ok &= route<compact_game>("compact-shared",{local_buttons,240},b);
    for(unsigned lead:{0,2}) for(unsigned gap:{60,150,300}) {
        trial q{.ticks=1200,.link={.latency=usec{30000}},.lead=lead,.gap_ms=gap};
        ok &= route("gap",q,b);
        ok &= route<compact_game>("compact-gap",q,b);
    }
    for(unsigned ms:{30,40,50}) ok &= route(std::format("rtt{}",ms*2),{move,1200,1,8,{.latency=usec{ms*1000}}},b);
    for(unsigned i=0;i<2;++i) ok &= route("soak",{move,36000,1,8,wan},b);
    return ok?0:1;
}
}
