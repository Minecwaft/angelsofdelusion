import std;
import hoshino;
import nangong;
import madi.bench;
namespace {
using namespace nangong;
bool tails=false;
template<class Fn> auto latency(Fn work) {
    std::array<std::uint64_t,10000> samples{};
    static const double ns=[] {
        auto hz=hoshino::clock::qpc_frequency();
        auto a=hoshino::clock::sample_clock(),b=a;
        do b=hoshino::clock::sample_clock();while(b.qpc-a.qpc<hz/100);
        return 1e9/hoshino::clock::calibrated_tsc_hz(a,b,hz);
    }();
    auto now=[] {
        unsigned cpu;
        auto tick=__builtin_ia32_rdtscp(&cpu);
        __builtin_ia32_lfence();
        return tick;
    };
    for(auto& dt:samples) {
        auto begin=now();
        work();
        dt=std::uint64_t((now()-begin)*ns+0.5);
    }
    std::ranges::sort(samples);
    return std::array{double(samples[9499]),double(samples[9899]),double(samples.back())};
}
template<class A,class B>
bool compare(std::string_view name,unsigned n,unsigned players,unsigned bytes,unsigned peak,
             A control,B subject,bool equivalent=true) {
    auto expected=control(),actual=subject();
    if(equivalent && expected!=actual) return false;
    auto a=[&]{auto v=control();madi::bench::do_not_optimize!(v);};
    auto b=[&]{auto v=subject();madi::bench::do_not_optimize!(v);};
    auto ca=madi::bench::count(a),cb=madi::bench::count(b);
    auto pair=madi::bench::measure_pair(a,b,madi::bench::adaptive{.epochs=31,
        .min_time=std::chrono::microseconds(250),.max_time=std::chrono::seconds(30),.resamples=4096});
    if(!pair || !ca || !cb || !ca->allocations_tracked || !cb->allocations_tracked ||
        ca->allocations || cb->allocations || pair->subject.epochs!=31) return false;
    auto& x=pair->baseline;auto& y=pair->subject;
    auto ta=tails?latency(a):std::array{x.p95_ns,x.max_ns,x.max_ns};
    auto tb=tails?latency(b):std::array{y.p95_ns,y.max_ns,y.max_ns};
    std::println("{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{}",name,n,players,
        equivalent,bytes,peak,x.ns_per_op,y.ns_per_op,pair->ratio,pair->ratio_ci_low,pair->ratio_ci_high,
        ta[0],tb[0],ta[1],tb[1],ta[2],tb[2],ca->allocations,cb->allocations,
        ca->thread_cycles,cb->thread_cycles,ca->context_switches,cb->context_switches);
    return true;
}
// Isolate the cursor change with identical storage and single-thread
// enqueue/drain patterns. Both models omit production epoch diagnostics.
struct ring {
    std::array<unsigned,1024> data{};
    alignas(64) std::atomic<unsigned> head{};
    alignas(64) std::atomic<unsigned> tail{};
    unsigned cached{};
    template<bool cache> unsigned cycle(unsigned n) {
        unsigned sum=0;
        for(unsigned i=0;i<n;++i) {
            auto t=tail.load(std::memory_order_relaxed);
            if(!cache || t-cached==data.size()) cached=head.load(std::memory_order_acquire);
            if(t-cached==data.size()) break;
            data[t%data.size()]=i;tail.store(t+1,std::memory_order_release);
        }
        auto end=tail.load(std::memory_order_acquire),h=head.load(std::memory_order_relaxed);
        while(h!=end) sum+=data[h++%data.size()];
        head.store(h,std::memory_order_release);
        return sum;
    }
};
struct table {
    struct row {unsigned player,context,key,modifier;};
    std::array<row,512> rows{};
    std::array<unsigned,65> offsets{};
    std::array<unsigned,1024> indices{};
    std::array<unsigned,512> compiled{};
    unsigned size,players;
    table(unsigned n,unsigned p):size(n),players(p) {
        for(unsigned i=0;i<n;++i) {
            auto& r=rows[i];
            r={i%p,(i/p)%3,(i*17)%64,(i+1)%64};
            compiled[i]=r.key|(r.modifier<<6)|(r.context<<12)|(r.player<<14);
        }
        unsigned k=0;
        for(unsigned code=0;code<64;++code) {
            offsets[code]=k;
            for(unsigned i=0;i<n;++i)
                if(rows[i].key==code || rows[i].modifier==code) indices[k++]=i;
        }
        offsets.back()=k;
    }
    template<unsigned variant> unsigned run() const {
        unsigned sum=0;
        std::uint64_t keys=0;
        for(unsigned e=0;e<128;++e) {
            auto code=e%64;
            keys^=1ull<<code;
            for(auto j=variant==2?offsets[code]:0;j<(variant==2?offsets[code+1]:size);++j) {
                auto i=variant==2?indices[j]:j;
                auto packed=compiled[i];
                auto r=variant==1?row{packed>>14,(packed>>12)&3,packed&63,(packed>>6)&63}:rows[i];
                if((code==r.key || code==r.modifier) && r.context==(r.player+e/16)%3 &&
                   (keys>>r.key&1) && (keys>>r.modifier&1)) sum+=i+1;
            }
        }
        return sum;
    }
};
enum class key_action { fire };
struct digital_lookup {
    struct key_pair {unsigned main,other;};
    std::array<key_pair,1024> dependencies{};
    std::array<unsigned,65> begin{};
    std::bitset<64> down{};
    unsigned count{};
    void compile(std::span<const binding> maps,unsigned context) {
        unsigned next=0;
        for(unsigned k=0;k<64;++k) {
            begin[k]=next;
            for(auto& b:maps) if(b.context==context) {
                if(b.code==k) dependencies[next++]={k,b.modifier};
                else if(b.modifier==k) dependencies[next++]={k,b.code};
            }
        }
        begin.back()=next;
    }
    unsigned toggle(unsigned k) {
        down[k]=!down[k];
        for(auto i=begin[k];i<begin[k+1];++i) {
            auto other=dependencies[i].other;
            if(other==1024 || down[other]) count+=down[k]?1u:~0u;
        }
        return count?32767:0;
    }
};
bool routing(unsigned n,unsigned players) {
    std::vector<bindings<key_action,512>> current(players);
    std::vector<state> states(players);
    std::vector<digital_lookup> compiled(players);
    std::vector<binding> maps(n/players);
    for(unsigned p=0;p<players;++p) {
        if(!current[p].assign(0,{p,1})) return false;
        states[p].id={p,1};
        for(unsigned j=0;j<maps.size();++j) {
            auto& b=maps[j];
            b.player=p;b.context=(j+p)%3;b.code=(j*17)%64;
            b.modifier=j%2?(b.code+1)%64:1024;
            b.shared=1;
            if(!current[p].bind(key_action::fire,b)) return false;
        }
        compiled[p].compile(maps,p%3);
    }
    auto scan=[&] {
        unsigned sum=0;
        for(unsigned i=0;i<128;++i) for(unsigned p=0;p<players;++p) {
            auto& s=states[p];s.keys.flip(i%64);
            current[p].update(s,{},p,p%3);
            sum+=current[p].read(key_action::fire).x;
        }
        return sum;
    };
    auto lookup=[&] {
        unsigned sum=0;
        for(unsigned i=0;i<128;++i) for(auto& c:compiled) sum+=c.toggle(i%64);
        return sum;
    };
    return compare("lookup",n,players,players*sizeof(digital_lookup),0,scan,lookup);
}
using wide=unsigned __int128;
using u64=std::uint64_t;
struct divider {
    u64 d,m;
    explicit divider(u64 length):d(length),m(~u64{}/length) {}
    u64 divide(u64 x) const noexcept {
        // m underestimates by at most one unit in the last place. For
        // 64-bit x, the quotient is exact or one low.
        auto q=u64(wide(x)*m>>64);
        return q+(x-q*d>=d);
    }
    unsigned fraction(u64 x,unsigned mode) const noexcept {
        if(!mode || x>~u64{}/65535) return unsigned(wide(x)*65535/d);
        return unsigned(mode==1?x*65535/d:divide(x*65535));
    }
};
bool arithmetic() {
    std::mt19937_64 random(105);
    for(unsigned i=0;i<100000;++i) {
        u64 d=i%2?random()|1:1+random()%10000001;
        divider div(d);
        for(u64 x:{u64(0),d-1,d,random()%d})
            if(div.fraction(x,0)!=div.fraction(x,1) || div.fraction(x,0)!=div.fraction(x,2)) return false;
    }
    bool ok=true;
    for(unsigned n:{1,2,4,8,16,32,64,128}) {
        std::array<u64,128> raw{};
        u64 duration=83333+random()%2;
        divider cached(duration);
        for(auto& x:raw) x=random()%duration;
        auto run=[&](unsigned mode) {
            u64 sum=0;
            auto div=mode==3?cached:divider(duration);
            for(unsigned i=0;i<n;++i) sum+=div.fraction(raw[i],mode);
            return sum;
        };
        for(unsigned k:{1,2,3}) ok &= compare(k==1?"guard64":k==2?"reciprocal":"reuse",n,1,sizeof cached,0,
            [&]{return run(0);},[&]{return run(k);});
    }
    for(unsigned n:{8,32,128,512}) {
        std::array<int,512> values{};
        for(auto& x:values) x=int(random()%65535)-32767;
        transform scale{321,30001,-1650,2};
        divider range(scale.limit-scale.dead);
        auto scaled=[&](bool compiled) {
            int sum=0;
            for(unsigned i=0;i<n;++i) {
                int v=values[i];
                if(!compiled) {sum+=scale(v);continue;}
                auto x=std::int64_t(range.divide(u64(std::clamp(std::abs(v),scale.dead,scale.limit)-scale.dead)*32767));
                x=x*x/32767;
                sum+=int(std::clamp<std::int64_t>((v<0?-x:x)*scale.gain/1000,-32767,32767));
            }
            return sum;
        };
        ok &= compare("analog",n,1,sizeof range,0,[&]{return scaled(false);},[&]{return scaled(true);});
    }
    return ok;
}
bool devices_and_timeline() {
    bool ok=true;
    for(unsigned n:{1,2,4,8,16,32}) {
        std::array<u64,32> tokens{};
        auto opened = hoshino::bounded_map<u64,unsigned>::open(32);
        if (!opened) return false;
        auto& index = *opened;
        for(unsigned i=0;i<n;++i) {tokens[i]=105+17*i;if(!index.insert(tokens[i],i)) return false;}
        std::array<u64,256> reports{};
        for(unsigned i=0;i<reports.size();++i) reports[i]=tokens[(i/8)%n];
        auto lookup=[&](unsigned k) {
            unsigned last=0,sum=0;
            for(unsigned j=0;j<reports.size();++j) {
                auto v=reports[j];
                if(k==2) last=index.find_or(v,n);
                else if(k==3) last=(j/8)%n;
                else if(!k || tokens[last]!=v) last=unsigned(std::find(tokens.begin(),tokens.begin()+n,v)-tokens.begin());
                if(last>=n || tokens[last]!=v) return ~0u;
                sum+=last;
            }
            return sum;
        };
        for(unsigned k:{1,2,3}) ok &= compare(k==1?"last-device":k==2?"bounded-map":"resolved",256,n,
            k==2?12*n:4,0,[&]{return lookup(0);},[&]{return lookup(k);},k!=3);
        auto aggregate=[&](unsigned mode) {
            std::array<unsigned,32> state{},sources{};
            unsigned held=0,hash=0;
            for(unsigned i=0;i<256;++i) {
                unsigned slot=i%n,old=state[slot],now=old;
                if((i/n)%4==1) now^=1u<<((i/n/4+slot%2)%8);
                if(i%61==0) now=0;
                state[slot]=now;
                unsigned previous=held;
                if(mode==2 || mode==3) {
                    for(auto bits=old^now;bits;bits&=bits-1) {
                        unsigned b=std::countr_zero(bits),mask=1u<<b;
                        auto& v=sources[b];
                        if(mode==2) v+=(now&mask)?1u:~0u;
                        else v^=1u<<slot;
                        held=v?held|mask:held&~mask;
                    }
                } else if(!mode || old!=now) {
                    held=0;for(unsigned j=0;j<n;++j) held|=state[j];
                }
                hash=hash*31+held+((held^previous)<<8);
            }
            return hash;
        };
        for(unsigned k:{1,2,3}) ok &= compare(k==1?"conditional-or":k==2?"contributors":"source-mask",256,n,
            k==1?0:128,0,[&]{return aggregate(0);},[&]{return aggregate(k);});
    }
    return ok;
}
struct compact_edge {std::uint16_t fraction,control;int x,y;};
static_assert(sizeof(compact_edge)==12);
template<unsigned N> bool construction() {
    bool ok=true;
    using full=precise_packet<N>;
    full reused{};
    std::array<full,4> history{};
    std::array<compact_edge,N> small{};
    for(unsigned k:{0u,1u,N,N+1}) {
        if(k==1 && N==1 && reused.count==1) continue;
        auto run=[&](unsigned mode) {
            full local{};
            auto& p=mode==0?local:reused;
            if(mode==1) std::fill_n(p.actions.begin(),p.count,action{});
            if(mode==2) p={};
            p.count=std::min(k,N);p.held=p.count%2;p.x=42;
            for(unsigned i=0;i<p.count;++i) {
                auto f=std::uint16_t(65535*i/N),c=std::uint16_t(i%2?0:32768);
                p.actions[i]={i,f,c,int(i),0};
                if(mode==3) small[i]={f,c,int(i),0};
            }
            if(mode==3) {
                madi::bench::do_not_optimize!(small.data());
                for(unsigned i=0;i<p.count;++i) {
                    auto e=small[i];p.actions[i]={i,e.fraction,e.control,e.x,e.y};
                }
            }
            if(k>N) return ~0u;
            if(!p.valid()) return ~1u;
            history[k%4]=p;
            madi::bench::do_not_optimize!(history.data());
            return p.count+p.held;
        };
        for(unsigned mode:{1,2,3}) {
            reused={};
            ok &= compare(mode==1?"clear-used":mode==2?"caller-owned":"compact-replay",N,k,
                mode==3?sizeof small+16:sizeof(full),k,[&]{return run(0);},[&]{return run(mode);});
        }
    }
    return ok;
}
bool bursts() {
    using T=pointer_tick<4,32>;
    std::array<observation,34> events{};
    for(unsigned i=0;i<events.size();++i) events[i]={i+1,i+1,{0,1},input_kind::mouse,1u<<(i%2),1,-2};
    auto aim=[](checkpoint p) noexcept {return std::pair{int(p.x),int(p.y)};};
    auto map=[](unsigned i) noexcept {return std::optional<unsigned>{i};};
    bool ok=true;
    for(unsigned n:{0,1,4,5,16,32,33}) {
        auto run=[&]<class C>() {
            C c;c.rebase({{0,1}});
            auto sample=c.collect(std::span{events}.first(n),0,40,aim,map);
            if(!sample) return c.last_failure().required;
            auto in=C::tiers::encode(sample->packet);
            madi::bench::do_not_optimize!(in.data());
            auto p=C::tiers::expand(in);
            return p.valid()?p.count+unsigned(p.x):~0u;
        };
        ok &= compare("promote",n,1,sizeof(T::sample),n,[&]{return run.template operator()<pointer_tick<31,32>>();},
            [&]{return run.template operator()<T>();});
    }
    return ok;
}
// Single writer. The release fence after odd synchronizes with the
// reader's acquire fence if any relaxed payload load sees that update.
// Coherence then forbids reading the previous even sequence again.
struct alignas(64) published {
    std::atomic<u64> version{},x{},y{},id{};
    template<bool stores> void write(u64 value,u64 generation) noexcept {
        auto v=version.load(std::memory_order_relaxed);
        if constexpr(stores) {
            version.store(v+1,std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_release);
        } else version.fetch_add(1,std::memory_order_acq_rel);
        x.store(value,std::memory_order_relaxed);y.store(~value,std::memory_order_relaxed);
        id.store(generation,std::memory_order_relaxed);
        if constexpr(stores) version.store(v+2,std::memory_order_release);
        else version.fetch_add(1,std::memory_order_release);
    }
    unsigned read(bool pause) const noexcept {
        for(unsigned i=0;i<3;++i) {
            auto a=version.load(std::memory_order_acquire);
            if(a&1) {if(pause) __builtin_ia32_pause();continue;}
            auto left=x.load(std::memory_order_relaxed),right=y.load(std::memory_order_relaxed);
            auto generation=id.load(std::memory_order_relaxed);
            std::atomic_thread_fence(std::memory_order_acquire);
            if(a==version.load(std::memory_order_relaxed)) return left==~right && generation<=2?0:2;
        }
        return 1;
    }
};
bool stress_store() {
    published p;
    p.write<true>(0,1);
    std::atomic<unsigned> ready{},bad{},busy{};
    std::atomic<bool> done{};
    std::vector<std::jthread> readers;
    p.version.store(3);
    p.x.store(42); // suspend halfway through an update
    for(unsigned i=0;i<8;++i) readers.emplace_back([&]{
        for(unsigned j=0;j<10000;++j) if(p.read(false)!=1) ++bad;
        ++ready;
        unsigned misses=0;
        while(!done.load()) {
            auto status=p.read(false);
            if(status==2) ++bad;
            misses+=status==1;
        }
        busy+=misses;
    });
    while(ready.load()!=8) std::this_thread::yield();
    p.y.store(~u64{42});p.version.store(4,std::memory_order_release);
    for(unsigned i=0;i<500000;++i) p.write<true>(i,1);
    done=true;readers.clear();
    std::println("forced busy 80000, concurrent busy {}, failures {}",busy.load(),bad.load());
    return !bad && !p.read(false);
}
bool publication() {
    bool ok=true;
    for(unsigned n:{1,2,4}) for(unsigned mode:{1,2,3,4}) {
        published a,b;
        a.write<false>(0,1);b.write<true>(0,1);
        std::atomic<bool> stop{};
        std::atomic<unsigned> errors{},ready{};
        std::vector<std::jthread> threads;
        for(unsigned i=0;i<n;++i) threads.emplace_back([&] {
            ++ready;
            while(!stop.load(std::memory_order_relaxed)) {
                if(a.read(false)==2 || b.read(mode==4)==2) ++errors;
            }
        });
        while(ready.load()!=n) std::this_thread::yield();
        auto run=[&]<bool stores,bool filter>(published& p) {
            u64 value=0;
            for(unsigned i=0;i<128;++i) {
                if(i%8==0) ++value;
                if(!filter || i%8==0 || i==63 || i==127)
                    p.write<stores>(value,i==63 || i==127?0:i<64?1:2);
            }
            return p.x.load();
        };
        ok &= compare(mode==1?"store":mode==2?"filter":mode==3?"store-filter":"pause",128,n,sizeof a,0,
            [&]{return run.template operator()<false,false>(a);},[&]{
                if(mode==1) return run.template operator()<true,false>(b);
                if(mode==2) return run.template operator()<false,true>(b);
                if(mode==3) return run.template operator()<true,true>(b);
                return run.template operator()<false,false>(b);
            });
        stop=true;threads.clear();ok &= !errors;
    }
    return ok;
}
struct row {observation e;u64 epoch;};
bool layouts() {
    bool ok=true;
    for(unsigned n:{4,16,128,1024,16384}) {
        std::vector<observation> records(n);
        std::vector<u64> epochs(n);
        std::vector<row> packed(n);
        std::array<row,128> local{};
        std::vector<unsigned> narrow(n);
        std::atomic<u64> high{},delay{};
        auto run=[&](unsigned mode) {
            u64 peak=0,lag=0,sum=0;
            for(unsigned i=0;i<n;++i) {
                observation e{.time=i,.sequence=i+1,.x=int(i)};
                if(mode==1) packed[i]={e,4};
                else if(mode==2) local[i]={e,4};
                else {
                    records[i]=e;
                    if(mode==3) narrow[i]=4;else epochs[i]=4;
                }
                if(mode>=4) {peak=std::max(peak,u64(i+1));lag=std::max(lag,u64(i%11));}
                else {
                    if(i+1>high.load(std::memory_order_relaxed)) high.store(i+1,std::memory_order_relaxed);
                    if(i%11>delay.load(std::memory_order_relaxed)) delay.store(i%11,std::memory_order_relaxed);
                }
            }
            if(mode>=4) {high.store(peak);delay.store(lag);}
            std::atomic_signal_fence(std::memory_order_seq_cst);
            for(unsigned i=0;i<n;++i) {
                auto v=mode==1?packed[i]:mode==2?local[i]:row{records[i],mode==3?narrow[i]:epochs[i]};
                if(v.epoch==4) sum+=v.e.sequence;
            }
            return sum;
        };
        for(unsigned k:{1,2,3,4}) {
            if(k==2 && n>128) continue;
            ok &= compare(k==1?"packed":k==2?"inline":k==3?"epoch32":"sampled-stats",n,1,
                k==2?sizeof local:n*(k==3?68:72),n,[&]{return run(0);},[&]{return run(k);},k<3);
        }
    }
    return ok;
}
bool controllers() {
    bool ok=true;
    // A report uses six values and a button. All four variants feed
    // independent gameplay and UI queues. Snapshot rows use one local
    // observation as the carrier, without changing the production schema.
    events<2048> a,b;
    using axes=std::array<int,6>;
    struct report {axes values;unsigned button;};
    std::array<report,256> stream{};
    for(unsigned count:{1,2,4,8}) for(unsigned hz:{125,250,500,1000,2000,4000,8000})
    for(unsigned kind=0;kind<7;++kind) {
        auto size=32*count;
        for(unsigned j=0;j<size;++j) {
            auto& r=stream[j];r={};
            int t=int(j/count);
            if(kind==1) r.values[0]=t%3;
            if(kind==2) r.values[1]=t*885;
            if(kind==3) r.values.fill(t*902);
            if(kind==4) r.values[4]=t*1000;
            if(kind==5) r.button=t%2;
            if(kind==6) r.values[2]=t<16?4:-6;
        }
        auto run=[&](unsigned mode) {
            a.reset();b.reset();
            std::array<report,8> last{};
            unsigned seq=0;
            for(unsigned j=0;j<size;++j) {
                auto i=j%count;
                auto& r=stream[j];
                bool fresh=j<count || (kind==6 && j/count==16);
                auto time=u64(j/count)*10000000/hz;
                auto emit=[&](observation e) {
                    e.time=time;e.sequence=++seq;e.device={i,1+unsigned(kind==6 && j/count>=16)};
                    if(!a.push(e) || !b.push(e)) seq=~0u;
                };
                if(mode<2) {
                    for(unsigned c=0;c<6;++c) if(!mode || fresh || r.values[c]!=last[i].values[c])
                        emit({.type=input_kind::axis,.code=c,.x=r.values[c]});
                    if(fresh || r.button!=last[i].button) emit({.type=input_kind::button,.x=int(r.button)});
                } else {
                    unsigned mask=0;
                    for(unsigned c=0;c<6;++c) if(fresh || mode==2 || r.values[c]!=last[i].values[c]) mask|=1u<<c;
                    if(fresh || r.button!=last[i].button) mask|=64;
                    if(mask || mode==4) {
                        observation e{.type=input_kind::axis,.code=mask,.x=r.values[0],.y=r.values[1],
                            .low=r.values[2],.high=r.values[3],.flags=r.button,
                            .page=std::uint16_t(r.values[4]),.usage=std::uint16_t(r.values[5])};
                        emit(e);
                    }
                }
                last[i]=r;
            }
            unsigned hash=0;
            for(auto q:{&a,&b}) {
                std::array<report,8> out{};
                auto got=q->through(10000000,[&](const observation& e) noexcept -> result<void> {
                    auto& r=out[e.device.slot];
                    if(mode<2) {
                        if(e.type==input_kind::axis) r.values[e.code]=e.x;
                        else r.button=e.x;
                    } else {
                        axes v{e.x,e.y,e.low,e.high,e.page,e.usage};
                        if(mode==4) r.values=v;
                        else for(unsigned c=0;c<6;++c) if(e.code&(1u<<c)) r.values[c]=v[c];
                        r.button=e.flags;
                    }
                    return {};
                });
                if(!got || *got!=seq) return ~0u;
                for(auto& r:out) {for(auto x:r.values) hash=hash*31+x;hash+=r.button;}
            }
            return hash;
        };
        for(unsigned k:{1,2,3,4}) {
            auto label=std::format("pad-{}-{}Hz-{}",kind,hz,k);
            auto reference=[&]{return run(0);};
            auto candidate=[&]{return run(k);};
            if(reference()!=candidate()) return false;
            ok &= compare(label,size,count,2*2048*72,size*7,reference,candidate,false);
        }
    }
    return ok;
}
struct handoff {
    std::vector<row> rows;
    alignas(64) std::atomic<unsigned> head{};
    alignas(64) std::atomic<unsigned> tail{};
    unsigned cached{},generation{};
    alignas(64) std::atomic<unsigned> gate{};
    alignas(64) std::atomic<unsigned> result{};
    std::atomic<bool> stop{};
    bool stalled;
    std::jthread consumer;
    handoff(unsigned n,bool delayed):rows(n),stalled(delayed),consumer([this]{read();}) {}
    ~handoff() {stop=true;consumer.join();}
    void read() {
        unsigned pos=0,sum=0;
        while(!stop.load(std::memory_order_relaxed)) {
            auto end=tail.load(std::memory_order_acquire);
            if(end==pos || (stalled && end%rows.size())) {__builtin_ia32_pause();continue;}
            auto epoch=gate.load(std::memory_order_acquire);
            while(pos!=end) {
                auto& v=rows[pos++%rows.size()];
                if(v.epoch==epoch) sum+=unsigned(v.e.sequence);
            }
            if(pos%rows.size()==0) {result.store(sum,std::memory_order_relaxed);sum=0;}
            head.store(pos,std::memory_order_release);
        }
    }
    unsigned run(bool cache) {
        auto begin=tail.load(std::memory_order_relaxed);
        gate.store(++generation,std::memory_order_release);
        for(unsigned i=0;i<rows.size();++i) {
            auto pos=begin+i;
            if(!cache || pos-cached>=rows.size()) cached=head.load(std::memory_order_acquire);
            if(pos-cached>=rows.size()) return ~0u;
            rows[i]={{.sequence=i+1},generation};
            tail.store(pos+1,std::memory_order_release);
        }
        while(head.load(std::memory_order_acquire)!=unsigned(begin+rows.size())) __builtin_ia32_pause();
        return result.load(std::memory_order_relaxed);
    }
};
bool extended() {
    bool ok=true;
    for(unsigned n:{4,16,128,1024,16384}) for(bool stalled:{false,true}) {
        handoff q(n,stalled);
        if(q.run(false)!=n*(n+1)/2) return false;
        ok &= compare(stalled?"spsc-stall":"spsc",n,1,unsigned(sizeof q+n*sizeof(row)),n,
            [&]{return q.run(false);},[&]{return q.run(true);});
    }
    for(unsigned n:{1,2,4,8}) {
        input<128,8> q(0,{},true,true);
        auto controller=[&](bool batch) {
            q.gameplay.reset();q.ui.reset();
            unsigned sum=0;
            for(unsigned i=0;i<n;++i) {
                auto captured=u64(hoshino::clock::qpc());
                auto published=batch?u64(hoshino::clock::qpc()):0;
                for(unsigned c=0;c<7;++c) q.ingest({captured,i,c==6?input_kind::button:input_kind::axis,c,c==6?1:int(c)+1},
                    batch?published:u64(hoshino::clock::qpc()));
            }
            auto add=[&](observation e) noexcept -> result<void> {sum+=e.x;return {};};
            if(!q.gameplay.through(~u64{},add) || !q.ui.through(~u64{},add)) return ~0u;
            return sum;
        };
        ok &= compare("qpc-per-report",n,1,sizeof q,7*n,[&]{return controller(false);},[&]{return controller(true);},false);
    }
    for(unsigned n:{8,32,128,512}) {
        std::array<binding,512> maps{};
        std::array<int,512> compiled{};
        auto compile=[&] {
            unsigned checksum=0;
            for(unsigned i=0;i<n;++i) {
                auto& b=maps[i];b.code=i%64;b.modifier=i%3?(i+3)%64:1024;
                b.scale.gain=i%2?-675:1175;b.threshold=9000;b.release_threshold=7000;
                compiled[i]=b.scale(32767);checksum+=unsigned(compiled[i]);
            }
            return checksum;
        };
        compile();
        auto evaluate=[&](bool digital) {
            unsigned hash=0;
            u64 state=0;
            std::bitset<512> active{};
            for(unsigned key=0;key<64;++key) {
                state^=u64{1}<<key;
                int total=0;
                for(unsigned i=0;i<n;++i) {
                    auto& b=maps[i];
                    bool pressed=(state>>b.code)&1;
                    int value=digital?(pressed?compiled[i]:0):b.scale(pressed?32767:0);
                    active[i]=std::abs(value)>=(active[i]?b.release_threshold:b.threshold);
                    if(active[i] && (b.modifier==1024 || (state>>b.modifier&1))) total+=value;
                }
                hash=hash*31+unsigned(std::clamp(total,-32767,32767));
            }
            return hash;
        };
        ok &= compare("digital-gain",n,1,n*4,0,[&]{return evaluate(false);},[&]{return evaluate(true);});
        ok &= compare("recompile",n,1,n*4,0,[&]{return evaluate(false);},[&]{compile();return evaluate(true);});
    }
    for(unsigned n:{1,4,8,16,32,64,128}) {
        precise_packet<128> packet{};
        auto assemble=[&](bool view) {
            packet.count=n;packet.held=n%2;
            for(unsigned i=0;i<n;++i) packet.actions[i]={i,std::uint16_t(i),std::uint16_t(i%2?0:32768),1,2};
            if(!packet.valid()) return ~0u;
            auto consume=[](std::span<const action> actions) {
                madi::bench::do_not_optimize!(actions.data());
                unsigned sum=0;for(auto& a:actions) sum+=a.x;
                return sum;
            };
            if(view) return consume(std::span{packet.actions}.first(n));
            auto copy=packet;
            return consume(std::span{copy.actions}.first(n));
        };
        ok &= compare("local-view",n,1,sizeof packet,0,[&]{return assemble(false);},[&]{return assemble(true);});
    }
    return ok;
}
unsigned isqrt(unsigned v) {
    unsigned r=0;
    for(unsigned bit=1u<<30;bit;bit>>=2) {
        if(v>=r+bit) {v-=r+bit;r=(r>>1)+bit;}
        else r>>=1;
    }
    return r;
}
}
template<class T> void layout(std::string_view name) {
    using namespace std::meta;
    constexpr auto fields=std::define_static_array(nonstatic_data_members_of(^^T,access_context::unchecked()));
    template for(constexpr auto field:fields) {
        constexpr auto offset=offset_of(field).bytes;
        std::println("{},{},{},{},{},{},{}",name,sizeof(T),alignof(T),identifier_of(field),
            offset,size_of(type_of(field)),offset/64);
    }
}
int main(int argc,char** argv) {
    if(argc==2 && std::string_view(argv[1])=="--stress-store") return stress_store()?0:1;
    if(argc==2 && std::string_view(argv[1])=="--layout") {
        std::println("type,bytes,alignment,member,offset,memberBytes,line");
        layout<nangong::observation>("observation");
        layout<nangong::events<>>("queue");
        layout<nangong::presentation>("presentation");
        layout<nangong::binding>("binding");
        layout<nangong::action>("action");
        layout<nangong::precise_packet<2>>("normal");
        layout<nangong::precise_packet<16>>("overflow");
        layout<nangong::physical_baseline<32>>("baseline");
        layout<row>("packed");
        layout<compact_edge>("compact");
        return 0;
    }
    std::println("case,size,players,equivalent,modelBytes,peak,control,subject,ratio,low,high,a95,b95,a99,b99,aMax,bMax,aAlloc,bAlloc,aCycles,bCycles,aSwitch,bSwitch");
    bool ok=true;
    if(argc==2 && std::string_view(argv[1])=="--extended") {
        tails=true;
        return extended()?0:1;
    }
    ok &= arithmetic() && devices_and_timeline() && bursts();
    ok &= construction<1>() && construction<2>() && construction<4>() && construction<8>();
    ok &= construction<16>() && construction<32>() && construction<64>() && construction<128>();
    ok &= publication();
    ok &= layouts();
    ok &= controllers();
    ring a,b;
    for(unsigned n:{1,134,1024,2048})
        ok &= compare("cursor",n,1,sizeof a,std::min(n,1024u),[&]{return a.cycle<false>(n);},[&]{return b.cycle<true>(n);});
    for(unsigned n:{8,32,128,512}) for(unsigned p:{1,2,4,8}) {
        ok &= routing(n,p);
        table t(n,p);
        auto scan=[&]{return t.run<0>();};
        ok &= compare("compiled",n,p,4*n,0,scan,[&]{return t.run<1>();});
        ok &= compare("indexed",n,p,8*n+sizeof t.offsets,0,scan,[&]{return t.run<2>();});
    }
    std::array<unsigned,8000> raw{};
    std::mt19937 rng(105);
    for(auto& v:raw) v=rng();
    for(unsigned n:{125,500,1000,8000}) {
        // Synthetic 10-bit HID fields. Descriptor offsets exclude the report ID.
        std::array<unsigned,3> offset{0,10,20},mask{1023,1023,1023};
        auto decode=[&](bool compiled) {
            unsigned sum=0;
            for(unsigned i=0;i<n;++i) for(unsigned j=0;j<3;++j) {
                unsigned pos=offset[j];
                auto width=(j==2?30:offset[j+1])-pos;
                sum+=(raw[i]>>pos)&(compiled?mask[j]:(1u<<width)-1);
            }
            return sum;
        };
        ok &= compare("hid",n,1,sizeof mask,0,[&]{return decode(false);},[&]{return decode(true);});
        auto axes=[&](bool changed) {
            unsigned last=0,writes=0;
            for(unsigned i=0;i<n;++i) {
                auto x=raw[i/8];
                if(!changed || i%127==0 || last!=x) {
                    last=x;++writes;madi::bench::do_not_optimize!(x);
                }
            }
            return writes;
        };
        ok &= compare("changes",n,1,4,n,[&]{return axes(false);},[&]{return axes(true);},false);
        std::array<action,128> full{};
        struct compact {std::uint16_t time,control;int x,y;};
        std::array<compact,128> small{};
        auto encode=[&]<bool packed>() {
            unsigned sum=0;
            for(unsigned i=0;i<n;++i) {
                auto j=i%128;
                auto x=int(raw[i]),y=int(raw[n-1-i]);
                if constexpr(packed) small[j]={std::uint16_t(i),1,x,y};
                else full[j]={j,std::uint16_t(i),1,x,y};
                if(j==127 || i+1==n) {
                    if constexpr(packed) {madi::bench::do_not_optimize!(small.data());}
                    else {madi::bench::do_not_optimize!(full.data());}
                    sum+=unsigned(x)+unsigned(y);
                }
            }
            return sum;
        };
        ok &= compare("compact",n,1,sizeof small,128,[&]{return encode.template operator()<false>();},
            [&]{return encode.template operator()<true>();});
        auto error=0;
        for(unsigned i=0;i<n;++i) {
            int x=int(raw[i]&65535)-32768,y=int(raw[i]>>16)-32768;
            auto len=int(isqrt(unsigned(x*x)+unsigned(y*y)));
            int fixed=len>3000?int(std::int64_t(x)*std::min(len-3000,29767)*32767/(29767LL*len)):0;
            error=std::max(error,std::abs(radial({x,y},3000)->x-fixed));
        }
        std::println("radial,{},{}",n,error);
        auto response=[&](bool fixed) {
            int sum=0;
            for(unsigned i=0;i<n;++i) {
                int x=int(raw[i]&65535)-32768,y=int(raw[i]>>16)-32768;
                if(!fixed) sum+=radial({x,y},3000)->x;
                else {
                    auto len=int(isqrt(unsigned(x*x)+unsigned(y*y)));
                    if(len>3000) sum+=int(std::int64_t(x)*std::min(len-3000,29767)*32767/(29767LL*len));
                }
            }
            return sum;
        };
        ok &= compare("fixed",n,1,0,0,[&]{return response(false);},[&]{return response(true);},false);
    }
    return ok?0:1;
}
