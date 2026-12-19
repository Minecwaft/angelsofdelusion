import std;
import nangong;
import nangong_fixture;
import hoshino;
import madi.bench;
import sunna;

namespace {
template<class F> bool measure(std::string_view name,unsigned reports,unsigned budget,F work) {
    work();
    auto audit=madi::bench::count([&]{for(int i=0;i<100;++i) work();});
    if(!audit || !audit->allocations_tracked || audit->allocations) return false;
    std::vector<unsigned> ns(10000);
    nangong_fixture::tail_clock timer;
    for(auto& dt:ns) {
        auto start=timer.now();
        work();
        dt=timer.elapsed(start);
    }
    std::ranges::sort(ns);
    std::println("input,{},{},{},{},{},{},{},{},{}",name,reports,ns[4999],ns[9499],ns[9899],ns.back(),
        audit->thread_cycles,audit->context_switches,budget);
    return ns[9899]<budget;
}
template<sunna::security S,class G=nangong_fixture::game> bool sessions(nangong_fixture::pattern mode,unsigned interval) {
    bool ok=true;
    for(unsigned n:{2,4,8,20}) for(unsigned p:{0,1,2}) {
        nangong_fixture::metrics m{};
        auto valid=nangong_fixture::run<S,G>(n,p,m,mode,interval);
        std::println("network,{},{},{},{},{},{},{},{},{},{},{},{},{},{}",n,p,unsigned(S),m.p50,m.p95,m.p99,m.maximum,
            m.input_bytes,m.snapshot_bytes,m.replays,m.missing,m.cycles,m.switches,valid);
        ok &= valid && m.p99<(n==20?2000000u:1000000u);
    }
    return ok;
}
// Counterfactual delivery only. Both models include the same three tick
// copies. Immediate adds a fourth datagram with a separate loss draw.
void deadlines() {
    for(unsigned hz:{60,120,240}) for(unsigned latency:{1000,20000,40000,75000,125000})
    for(unsigned jitter:{0,4000}) for(unsigned lead:{0,1,2,3})
    for(unsigned service:{500u,1000000u/hz}) for(unsigned loss:{0,10,50}) {
        unsigned period=1000000/hz,deadline=(latency/period+lead)*period;
        unsigned missed=0,saved=0,earlier=0;
        std::uint64_t wait=0;
        std::mt19937 rng(105);
        for(unsigned i=0;i<10000;++i) {
            int remaining=rng()%period,phase=rng()%service;
            auto delivery=[&](int send) {
                auto delay=int(latency+rng()%(jitter+1));
                if(rng()%1000<loss) return 1000000;
                int at=send+delay;
                return at+(phase-at%int(service)+int(service))%int(service);
            };
            int regular=std::min({delivery(0),delivery(period),delivery(2*period)});
            int early=std::min(regular,delivery(-remaining));
            missed+=regular>int(deadline);
            saved+=regular>int(deadline) && early<=int(deadline);
            earlier+=(std::max(regular,int(deadline))-deadline+period-1)/period >
                     (std::max(early,int(deadline))-deadline+period-1)/period;
            wait+=remaining;
        }
        std::println("deadline,{},{},{},{},{},{},{},{},{},{},{},{}",hz,latency,jitter,lead,wait/10000,missed,saved,
            sizeof(nangong::action)+sizeof(unsigned),service,loss,earlier,48);
    }
}
bool inputs() {
    using namespace nangong;
    auto q=std::make_unique<input<1024,4>>(0);
    q->ui.enable(true);
    std::uint64_t seq=0;
    auto cycle=[&](unsigned count,unsigned players) {
        for(unsigned i=0;i<count;++i) q->ingest({++seq,i%players,input_kind::mouse,0,1,2});
        std::array<int,4> sums{};
        auto add=[&](const observation& e) noexcept -> result<void> {sums[e.device.slot]+=e.x;return {};};
        auto a=q->gameplay.through(seq,add);
        auto b=q->ui.through(seq,add);
        madi::bench::do_not_optimize!(sums);
        madi::bench::do_not_optimize!(a.has_value() && b.has_value());
    };
    bool ok=measure("report",1,5000,[&]{cycle(1,1);});
    ok &= measure("burst",512,6400000,[&]{cycle(512,1);});
    ok &= measure("presentation",1,1000,[&]{
        auto p=q->latest({0,1});
        if(p) madi::bench::do_not_optimize!(p->x);
    });
    std::array<precision<4>,4> builders{};
    std::array<precise_packet<4>,4> packets{};
    auto assemble=[&]{
        for(auto& p:builders) (void)p.open(0,16667);
        std::array<int,4> x{};
        for(unsigned i=1;i<=133;++i) for(unsigned player=0;player<4;++player) {
            x[player]+=int(i+player);
            if(i%32==0) (void)builders[player].edge(i*125,0,i%64!=0,x[player],int(seq));
        }
        for(unsigned j=0;j<4;++j) packets[j]=builders[j].seal(x[j],0);
        madi::bench::do_not_optimize!(packets.data());
    };
    ok &= measure("assembly",532,25000,assemble);
    // Exercise a competing writer separately from the uncontended sample.
    presentation live;
    std::atomic<bool> stop{};
    std::thread producer([&] {
        std::int64_t x=0;
        while(!stop.load(std::memory_order_relaxed)) {
            ++x;live.publish({{0,1},std::uint64_t(x),x,-x});
        }
    });
    // Exclude thread startup from the contention interval.
    while(true) {
        auto first=live.latest();
        if(first && first->sequence) break;
        std::this_thread::yield();
    }
    unsigned busy=0,invalid=0;
    ok &= measure("contended",1,1000,[&] {
        auto p=live.latest();
        if(!p) ++busy;
        else if(p->x!=-p->y || p->sequence!=std::uint64_t(p->x)) ++invalid;
    });
    stop=true;
    producer.join();
    std::println("contention,{},{},{}",10101,busy,invalid);
    return ok && !invalid && packets[0].valid() && !q->ui.stats().dropped;
}
}
int main(int argc,char** argv) {
    using enum nangong_fixture::pattern;
    auto arg=argc==2?std::string_view(argv[1]):std::string_view{};
    if(arg=="--compact") {
        using namespace nangong_fixture;
        bool ok=sessions<sunna::security::none,compact_shared>(mixed,4);
        ok &= sessions<sunna::security::aes128_gcm,compact_shared>(mixed,4);
        return ok?0:1;
    }
    if(!arg.empty() && arg!="--mixed" && arg!="--mixed-paced") return 2;
    auto mode=arg.empty()?normal:mixed;
    unsigned interval=arg=="--mixed-paced"?4:1;
    bool ok=inputs();
    deadlines();
    ok &= sessions<sunna::security::none>(mode,interval);
    ok &= sessions<sunna::security::aes128_gcm>(mode,interval);
    return ok?0:1;
}
