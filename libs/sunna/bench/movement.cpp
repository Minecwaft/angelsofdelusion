import std;
import sunna;
import sunna_fixture.movement;
import madi.bench;

namespace {
using namespace movement;
template<class G,security S> bool run(unsigned n,unsigned profile) {
    metrics m;
    auto valid=exercise<G,S>(n,profile,m);
    std::print("{},{},{},{}",shares_inputs<G>?"shared":"owner",n,profile,unsigned(S));
    for(auto d:{m.network,m.simulation,m.combined,m.clients,m.prediction,m.correction})
        std::print(",{},{},{},{}",d.median,d.p95,d.p99,d.maximum);
    std::println(",{},{},{},{},{},{},{},{},{},{},{},{},{},{},{:016x}{:016x},{}",m.bytes,m.snapshots,
        m.payload,m.missing,m.replayed,m.corrections,m.mispredictions,m.max_depth,m.cycles,m.switches,
        m.allocations,m.pressure,m.stale,m.input_bytes,m.hash.hi,m.hash.lo,m.snapshot_bound);
    return valid;
}
// Matched accepted transforms. RPC transport is covered separately by
// the model suites. Time only authority handlers and projection assembly.
template<class A,class B>
bool pair(std::string_view label,unsigned n,unsigned bytes,A a,B b) {
    if(a()!=b()) return false;
    auto first=[&]{auto sum=a();madi::bench::do_not_optimize!(sum);};
    auto second=[&]{auto sum=b();madi::bench::do_not_optimize!(sum);};
    auto ca=madi::bench::count(first),cb=madi::bench::count(second);
    auto r=madi::bench::measure_pair(first,second,madi::bench::adaptive{.epochs=31,
        .min_time=std::chrono::microseconds(500),.max_time=std::chrono::seconds(30),.resamples=4096});
    if(!ca || !cb || !ca->allocations_tracked || !cb->allocations_tracked ||
       ca->allocations || cb->allocations || !r || r->subject.epochs!=31) return false;
    auto& x=r->baseline;auto& y=r->subject;
    std::println("{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{}",label,n,bytes,
        x.ns_per_op,y.ns_per_op,r->ratio,r->ratio_ci_low,r->ratio_ci_high,x.p95_ns,y.p95_ns,
        x.max_ns,y.max_ns,x.max_ns,y.max_ns,ca->thread_cycles,cb->thread_cycles,
        ca->context_switches,cb->context_switches,ca->allocations+cb->allocations);
    return true;
}
bool comparisons() {
    std::println("case,players,storage,control,subject,ratio,low,high,a95,b95,a99,b99,aMax,bMax,aCycles,bCycles,aSwitch,bSwitch,allocations");
    for(unsigned n:{2,4,8,20,64,128,256}) {
        std::vector<order> orders(n);
        std::vector<movement_report> reports(n);
        std::vector<authority> actors(n);
        std::vector<movement_update> out(n);
        std::vector<unsigned> visible;
        for(unsigned j=0;j<n;++j) {
            auto i=sample(j%64,j+1);i.action=0;
            orders[j]={i,1};reports[j]={advance({},i),1};
            actors[j].owner={j,1};
            if(j%4!=3) visible.push_back(j);
        }
        auto apply=[&](bool use_report) {
            unsigned sum=0;
            for(unsigned j=0;j<n;++j) {
                auto& state=actors[j];
                state.last=0;state.accepted={};
                if(use_report) report(state,{j,1},reports[j]);
                else command(state,{j,1},orders[j]);
                sum+=unsigned(state.accepted.x)+state.accepted.facing;
            }
            madi::bench::do_not_optimize!(actors.data());
            return sum;
        };
        if(!pair("validation",n,n*sizeof(authority),[&]{return apply(false);},[&]{return apply(true);})) return false;
        for(unsigned j=0;j<n;++j) if(actors[j].refused || actors[j].accepted!=reports[j].proposed) return false;
        auto select=[&](bool cached) {
            unsigned count=0;
            for(unsigned j=0;j<(cached?visible.size():n);++j) {
                if(!cached && j%4==3) continue;
                auto id=cached?visible[j]:j;
                out[count++]={{id,1},1,1,actors[id].accepted};
            }
            madi::bench::do_not_optimize!(out.data());
            return count;
        };
        if(!pair("visibility",n,visible.size()*sizeof(unsigned),[&]{return select(false);},[&]{return select(true);})) return false;
        std::vector<movement_update> received(n);
        auto pack=[&](unsigned width) {
            std::span<const movement_update> pending{out.data(),visible.size()};
            unsigned count=0;
            auto sent=send_public_batches(pending,[&](std::span<const movement_update> records) noexcept -> result<void> {
                std::memcpy(received.data()+count,records.data(),records.size_bytes());
                count+=records.size();return {};
            },width);
            madi::bench::do_not_optimize!(received.data());
            return sent?count:0;
        };
        if(!pair("batches",n,n*sizeof(movement_update),[&]{return pack(sizeof(movement_update));},
            [&]{return pack(1024);})) return false;
        if(std::memcmp(received.data(),out.data(),visible.size()*sizeof(movement_update))) return false;
    }
    return true;
}
template<security S> bool sweep(unsigned n) {
    for(unsigned p=0;p<(n>20?1u:6u);++p)
        if(!run<shared,S>(n,p) || !run<owner,S>(n,p)) return false;
    return true;
}
}
int main(int argc,char** argv) {
    if(argc==2 && std::string_view(argv[1])=="pairs") return comparisons()?0:1;
    unsigned n{};
    if(argc!=2 || std::from_chars(argv[1],argv[1]+std::strlen(argv[1]),n).ec!=std::errc{}) return 1;
    std::print("model,players,profile,sealed");
    for(auto key:{"network","simulation","combined","clients","prediction","correction"})
        for(auto stat:{"Median","P95","P99","Max"}) std::print(",{}{}",key,stat);
    std::println(",bytes,snapshots,payload,missing,replayed,corrections,mispredictions,maxDepth,cycles,switches,allocations,pressure,late,inputBytes,hash,snapshotBound");
    return sweep<security::none>(n) && sweep<security::aes128_gcm>(n)?0:1;
}
