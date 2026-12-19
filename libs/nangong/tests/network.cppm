export module nangong_fixture;
import std;
import sunna;
import nangong;
import hoshino;
import madi.bench;

export namespace nangong_fixture {
struct tail_clock {
    double ns;
    tail_clock() noexcept {
        auto first=hoshino::clock::sample_clock(),last=first;
        auto hz=hoshino::clock::qpc_frequency();
        do last=hoshino::clock::sample_clock();while(last.qpc-first.qpc<hz/100);
        ns=1e9/hoshino::clock::calibrated_tsc_hz(first,last,hz);
    }
    static auto now() noexcept {
        unsigned cpu;
        auto stamp=__builtin_ia32_rdtscp(&cpu);
        __builtin_ia32_lfence();
        return stamp;
    }
    unsigned elapsed(std::uint64_t begin) const noexcept {return unsigned((now()-begin)*ns+0.5);}
};
using codec=nangong::packet_tiers<2,16>;
static_assert(sizeof(codec::input)<=sunna::single_input_limit);
struct game : codec {
    static constexpr auto disclosure = ::sunna::input_disclosure::shared;
    struct state {
        [[=sunna::replicated]] std::array<unsigned,20> scores{};
        constexpr bool operator==(const state&) const=default;
    };
    static void predict(state& s,const input& in,unsigned slot,sunna::tick t) noexcept {
        auto p=expand(in);
        s.scores[slot]+=p.held+p.x;
        for(unsigned j=0;j<p.count;++j) s.scores[slot]^=p.actions[j].x+t+p.actions[j].fraction;
    }
    static void step(state& s,std::span<const input> in,sunna::tick t) noexcept {
        for(unsigned i=0;i<in.size();++i) predict(s,in[i],i,t);
    }
};
struct owner_game : game {
    static constexpr auto disclosure=sunna::input_disclosure::owner_only;
    static void step(state& s,std::span<const input> in,sunna::tick t) noexcept {game::step(s,in,t);}
};
// Experimental contract. Only the action ordinal is implicit. Leave the
// production codec and wire fingerprint untouched during comparisons.
template<sunna::input_disclosure Disclosure> struct compact_game {
    static constexpr auto disclosure=Disclosure;
    static constexpr auto input_contract=codec::input_contract | (1ull<<48);
    using state=game::state;
    using input=std::array<unsigned,5+3*16>;
    static constexpr std::size_t normal_bytes=44;
    static constexpr std::size_t input_bytes(unsigned tag) noexcept {
        return tag==0?44:tag==1?sizeof(input):0;
    }
    static constexpr std::size_t input_bytes(const input& in) noexcept {return input_bytes(in[0]);}
    static input pack(const game::input& full) noexcept {
        input out{};
        std::copy_n(full.begin(),5,out.begin());
        for(unsigned i=0;i<std::min(full[2],16u);++i)
            std::copy_n(full.begin()+6+4*i,3,out.begin()+5+3*i);
        return out;
    }
    static game::input unpack(const input& small) noexcept {
        game::input out{};
        std::copy_n(small.begin(),5,out.begin());
        for(unsigned i=0;i<16;++i) {
            if(i<small[2]) out[5+4*i]=i;
            std::copy_n(small.begin()+5+3*i,3,out.begin()+6+4*i);
        }
        return out;
    }
    static auto expand(const input& in) noexcept {return codec::expand(unpack(in));}
    static bool valid_input(const input& in) noexcept {return codec::valid_input(unpack(in));}
    static input continue_input(const input& in) noexcept {return pack(codec::continue_input(unpack(in)));}
    static void predict(state& s,const input& in,unsigned slot,sunna::tick t) noexcept {
        game::predict(s,unpack(in),slot,t);
    }
    static void step(state& s,std::span<const input> in,sunna::tick t) noexcept {
        for(unsigned i=0;i<in.size();++i) predict(s,in[i],i,t);
    }
};
using compact_shared=compact_game<sunna::input_disclosure::shared>;
using compact_owner=compact_game<sunna::input_disclosure::owner_only>;
static_assert(sunna::session_fingerprint<compact_shared>()!=sunna::session_fingerprint<game>());
enum class pattern {mixed,normal,burst};
inline game::input sample(unsigned tick,pattern mode=pattern::mixed) noexcept {
    if(mode==pattern::burst || (mode==pattern::mixed && tick%17<5)) {
        nangong::precision<16> p;
        (void)p.open(0,1000);
        for(unsigned i=0;i<16;++i) (void)p.edge(50*i,1,i%2==0,tick+i,23);
        return codec::encode(p.seal(tick+4,19));
    }
    nangong::precision<2> p;
    (void)p.open(0,1000);
    if(tick%3==0) {
        (void)p.edge(125,1,true,tick,23);
        (void)p.edge(300,1,false,tick+2,21);
    }
    return codec::encode(p.seal(tick+4,19));
}
template<class G> auto generate(unsigned tick,pattern mode) noexcept {
    auto in=sample(tick,mode);
    if constexpr(requires {G::pack(in);}) return G::pack(in);
    else return in;
}
struct metrics {
    game::state final{};
    unsigned p50{},p95{},p99{},maximum{},replays{},missing{};
    std::size_t input_bytes{},snapshot_bytes{};
    std::uint64_t cycles{},switches{};
};
template<sunna::security S,class G=game> bool run(unsigned players,unsigned profile,metrics& m,pattern mode=pattern::mixed,unsigned interval=1) {
    using H=sunna::host<sunna::bus_endpoint,S>;
    using client=sunna::client_session<G,H>;
    using server=sunna::server_session<G,H>;
    constexpr auto fingerprint=sunna::session_fingerprint<G>();
    unsigned period=players==20?16667:8333;
    sunna::session_config cfg{.max_players=std::uint8_t(players),.tick_length=sunna::usec{period},
        .history=64,.snapshot_interval=interval,.input_lead=3,.prediction_diagnostics=true};
    auto budget=sunna::budget_for<G>(cfg);
    m.input_bytes=budget.input_bytes;m.snapshot_bytes=budget.snapshot_bytes;
    sunna::memory_bus bus({.seed=105,.max_nodes=std::uint16_t(players+1),.capacity=4096,
        .link={.loss_ppm=profile==2?10000u:profile?1000u:0u,.latency=sunna::usec{profile?20000*profile:1000},
               .jitter=sunna::usec{profile?4000:0},.reorder_ppm=profile?10000u:0u,.duplicate_ppm=profile?5000u:0u}});
    sunna::host_config options{.max_peers=players};
    options.peer.unreliable_queue_bytes=std::max(options.peer.unreliable_queue_bytes,
        std::uint32_t(budget.server_queue_bytes));
    options.fingerprint=fingerprint;
    auto server_node=bus.attach();
    if(!server_node) return false;
    auto host=H::open(std::move(*server_node),options);
    if(!host) return false;
    auto sim=server::open(*host,cfg);
    if(!sim) return false;
    std::vector<H> peers;
    std::vector<client> clients;
    peers.reserve(players);clients.reserve(players);
    options.max_peers=1;options.accept_incoming=false;
    if constexpr(S==sunna::security::aes128_gcm) options.server_key=host->identity();
    for(unsigned i=0;i<players;++i) {
        auto node=bus.attach();
        if(!node) return false;
        auto peer=H::open(std::move(*node),options);
        if(!peer) return false;
        peers.push_back(std::move(*peer));
        auto id=peers.back().connect(host->endpoint().local_address(),bus.now());
        if(!id) return false;
        auto c=client::open(peers.back(),*id,cfg);
        if(!c) return false;
        clients.push_back(std::move(*c));
    }
    bool ok=true;
    auto ignore=[](const auto&) noexcept {};
    auto clients_step=[&] {
        for(auto& c:clients) {
            c.update_with_inputs(bus.now(),ignore,[mode](sunna::tick t,sunna::usec) noexcept {return generate<G>(t,mode);});
            ok &= bool(c.status());
        }
        bus.advance(sunna::usec{period});
    };
    for(unsigned i=0;i<256;++i){sim->update(bus.now(),ignore);clients_step();}
    for(auto& c:clients) if(!c.ready()) return false;
    auto replay=sim->state();
    const auto initial_missing=sim->stats().inputs_missing;
    std::vector<unsigned> times(10000);
    tail_clock timer;
    auto audit=madi::bench::count([&] {
        for(auto& elapsed:times) {
            auto before=timer.now();
            auto ran=sim->update(bus.now(),ignore);
            elapsed=timer.elapsed(before);
            if(ran!=1){ok=false;break;}
            auto t=sim->current_tick();
            auto inputs=sim->inputs_at(t);
            if(!inputs){ok=false;break;}
            for(auto& in:*inputs) {
                auto p=G::expand(in);
                if(!p.valid() || (p.count && in!=generate<G>(t,mode))) ok=false;
            }
            G::step(replay,*inputs,t);
            ok &= replay==sim->state();
            clients_step();
        }
    });
    if(!ok || !audit || !audit->allocations_tracked || audit->allocations || !sim->status()) return false;
    m.cycles=audit->thread_cycles;m.switches=audit->context_switches;
    for(auto& c:clients) {
        m.replays+=c.stats().resimulated_ticks;
        if(!c.ready() || c.stats().desyncs) return false;
    }
    m.missing=sim->stats().inputs_missing-initial_missing;
    if(sim->stats().malformed) return false;
    for(auto& c:clients) if(c.stats().malformed || c.stats().send_errors) return false;
    m.final=sim->state();
    std::ranges::sort(times);
    m.p50=times[4999];m.p95=times[9499];m.p99=times[9899];m.maximum=times.back();
    if(sim->stats().send_errors) std::println("backpressure,{},{},{}",players,profile,sim->stats().send_errors);
    return m.replays>0 && !sim->stats().send_errors;
}
}
