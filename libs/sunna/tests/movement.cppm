export module sunna_fixture.movement;
import std;
import sunna;
import hoshino;
import madi.bench;

export namespace movement {
using namespace sunna;
struct [[=wire{}]] intent {
    std::int8_t x{},y{};
    std::uint8_t facing{},mode{};
    unsigned action{};
    bool operator==(const intent&) const=default;
};
struct [[=wire{}]] transform {
    int x{},y{};
    std::int8_t vx{},vy{};
    std::uint8_t facing{},mode{};
    bool operator==(const transform&) const=default;
};
static_assert(sizeof(intent)==8 && sizeof(transform)==12);
inline constexpr intent sample(unsigned slot,tick t) noexcept {
    return {std::int8_t((t/20+slot)%5-2),std::int8_t((t/3+slot)%3-1),
        std::uint8_t(t+slot),std::uint8_t(t%19==0),t%37==0?0xa17c0000u|slot:0};
}
inline constexpr transform advance(transform p,intent i) noexcept {
    p.vx=std::clamp<int>(i.x,-2,2);p.vy=std::clamp<int>(i.y,-2,2);
    p.x=std::clamp(p.x+p.vx,-512,512);p.y=std::clamp(p.y+p.vy,-512,512);
    p.mode=i.mode;p.facing=i.facing;
    return p;
}
struct world {
    [[=replicated]] std::array<transform,64> visible{};
    unsigned private_activations{};
    bool operator==(const world&) const=default;
};
template<input_disclosure Policy> struct game {
    using input=intent;
    using state=world;
    static constexpr auto disclosure=Policy;
    static constexpr unsigned input_contract=105;
    static constexpr bool replay_elision_safe=true;
    static bool valid_input(input i) noexcept {
        return i.x>=-2 && i.x<=2 && i.y>=-2 && i.y<=2 && i.mode<2 &&
            (!i.action || (i.action&~63u)==0xa17c0000u);
    }
    static input continue_input(input i) noexcept {i.action=0;return i;}
    static void step(state& w,std::span<const input> inputs,tick) noexcept {
        for(unsigned i=0;i<inputs.size();++i) {
            w.visible[i]=advance(w.visible[i],inputs[i]);
            w.private_activations+=inputs[i].action!=0;
        }
    }
    static void predict(state& w,const input& move,unsigned slot,tick) noexcept {
        w.visible[slot]=advance(w.visible[slot],move);
    }
};
using shared=game<input_disclosure::shared>;
using owner=game<input_disclosure::owner_only>;
static_assert(session_fingerprint<shared>()!=session_fingerprint<owner>());
static_assert(disclosed_bytes<owner>({})==0 && replicated_layout<world>::bytes==64*sizeof(transform));

using refresh=stream_policy<trigger::every_tick,delivery::replaceable,retention::refreshed>;
using movement_update=state_update<transform,refresh>;
struct [[=wire{}]] movement_report {transform proposed;tick time;};
struct [[=wire{}]] order {intent move;tick time;};
struct authority {
    peer_id owner{};
    transform accepted{};
    tick last{};
    unsigned refused{};
    stream_sender<transform,refresh> public_state;
    stream_receiver<transform,refresh,1> receiver;
    stream_history<transform,refresh,2> history;
    bool valid=true;
    bool allowed(peer_id from,tick time) const noexcept {return owner==from && time==last+1;}
};
[[=rpc{.delivery=proto::delivery::reliable_ordered,.channel=2}]]
void report(authority& a,peer_id from,const movement_report& r) noexcept {
    auto p=r.proposed;
    intent i{p.vx,p.vy,p.facing,p.mode};
    if(!a.allowed(from,r.time) || !owner::valid_input(i) || advance(a.accepted,i)!=p) {++a.refused;return;}
    a.accepted=p;a.last=r.time;
}
[[=rpc{.delivery=proto::delivery::reliable_ordered,.channel=3}]]
void command(authority& a,peer_id from,const order& o) noexcept {
    if(!a.allowed(from,o.time) || !owner::valid_input(o.move)) {++a.refused;return;}
    a.accepted=advance(a.accepted,o.move);a.last=o.time;
}
[[=refresh::route(4)]] void position(authority& a,const movement_update& u) noexcept {
    auto applied=a.receiver.accept(u,[&](const movement_update& m) noexcept {return a.history.append(m);});
    a.valid &= applied.has_value();
}
inline transform interpolate(const stream_history<transform,refresh,2>& h,float alpha) noexcept {
    auto current=h.recent(),old=h.recent(1);
    if(!current) return {};
    auto p=current->value;
    if(old) {
        alpha=std::clamp(alpha,0.f,1.f);
        p.x=int(std::lerp(float(old->value.x),float(p.x),alpha));
        p.y=int(std::lerp(float(old->value.y),float(p.y),alpha));
    }
    return p;
}
inline link_profile profile(unsigned i) noexcept {
    constexpr unsigned delay[]{1000,20000,40000,75000,125000,40000};
    constexpr unsigned loss[]{0,1000,10000,30000,50000,10000};
    return {.loss_ppm=loss[i],.burst_enter_ppm=i==5?20000u:0u,.burst_exit_ppm=200000,
        .burst_loss_ppm=100000,.latency=usec{delay[i]},.jitter=usec{i?4000:0},
        .reorder_ppm=i?10000u:0u,.reorder_delay=usec{20000},.duplicate_ppm=i?5000u:0u,
        .bytes_per_second=i?2000000u:0u};
}
struct distribution {
    unsigned median{},p95{},p99{},maximum{};
    void collect(std::vector<unsigned>& v) {
        std::ranges::sort(v);
        auto at=[&](unsigned p){return v[(v.size()*p+99)/100-1];};
        *this={at(50),at(95),at(99),v.back()};
    }
};
struct metrics {
    distribution combined,network,simulation,clients,correction,prediction;
    std::uint64_t bytes{},snapshots{},payload{},missing{},replayed{},corrections{},mispredictions{},
        max_depth{},cycles{},switches{},allocations{},pressure{},stale{},input_bytes{},snapshot_bound{};
    hoshino::hash128 hash{};
};
template<security S> struct measured_host : host<bus_endpoint,S> {
    using base=host<bus_endpoint,S>;
    std::uint64_t begin{};
    std::array<std::uint64_t,3> time{};
    explicit measured_host(base&& h):base(std::move(h)){}
    static result<measured_host> open(bus_endpoint e,host_config cfg) {
        auto h=base::open(e,cfg)??;
        return measured_host(std::move(h));
    }
    void observe(session_phase phase,bool start) noexcept {
        auto now=hoshino::clock::qpc();
        if(start) begin=now;
        else time[unsigned(phase)]+=now-begin;
    }
};
template<class G,security S> bool exercise(unsigned n,unsigned path,metrics& m) {
    if(!n || n>64 || path>5) return false;
    using H=measured_host<S>;
    using C=client_session<G,H>;
    using A=server_session<G,H>;
    unsigned period=n>8?16667:8333;
    session_config cfg{.max_players=std::uint8_t(n),.tick_length=usec{period},
        .history=128,.input_lead=4,.prediction_diagnostics=true};
    auto bounds=budget_for<G>(cfg);
    m.input_bytes=bounds.input_bytes;m.snapshot_bound=bounds.snapshot_bytes;
    memory_bus bus({.seed=105,.max_nodes=std::uint16_t(n+1),.capacity=std::max(4096u,n*128),.link=profile(path)});
    host_config options{.max_peers=n,.fingerprint=session_fingerprint<G>()};
    auto host=H::open(*bus.attach(),options);
    if(!host) return false;
    auto server=A::open(*host,cfg);
    if(!server) return false;
    std::vector<H> peers;
    std::vector<C> clients;
    std::array<peer_id,64> ids{};
    peers.reserve(n);clients.reserve(n);
    options.max_peers=1;options.accept_incoming=false;
    if constexpr(S==security::aes128_gcm) options.server_key=host->identity();
    for(unsigned i=0;i<n;++i) {
        auto peer=H::open(*bus.attach(),options);
        if(!peer) return false;
        peers.push_back(std::move(*peer));
        auto id=peers.back().connect(host->endpoint().local_address(),bus.now());
        if(!id) return false;
        auto c=C::open(peers.back(),*id,cfg);
        if(!c) return false;
        clients.push_back(std::move(*c));
    }
    bool ok=true;
    auto joined=[&](const auto& e) noexcept {
        if constexpr(std::same_as<std::remove_cvref_t<decltype(e)>,player_joined>) ids[e.slot]=e.peer;
    };
    auto ignore=[](const auto&) noexcept {};
    auto sample_local=[&](C& c) {
        c.update_with_inputs(bus.now(),ignore,[&](tick t,usec until) noexcept {
            ok &= until<=bus.now();
            return sample(c.slot(),t);
        });
        ok &= c.status().has_value();
    };
    for(unsigned i=0;i<512;++i) {
        server->update(bus.now(),joined);
        for(auto& c:clients) sample_local(c);
        bus.advance(usec{period});
    }
    if(!ok || server->players()!=n) return false;
    for(auto& c:clients) if(!c.ready()) return false;
    if(path==5 && !bus.partition(0,1,bus.now()+usec{1000000},bus.now()+usec{1500000})) return false;
    auto total=[&] {
        std::uint64_t bytes=0;
        for(auto id:std::span{ids}.first(n)) {
            auto stats=host->stats(id);
            if(!stats) ok=false;
            else bytes+=stats->bytes_sent;
        }
        return bytes;
    };
    auto before=total();
    auto initial=server->stats();
    auto replay=server->state();
    constexpr unsigned ticks=10000;
    std::vector<unsigned> combined(ticks),net(ticks),simulation(ticks),client_cost(ticks),correction,prediction(ticks);
    correction.reserve(ticks);
    auto frequency=hoshino::clock::qpc_frequency();
    auto elapsed=[&](auto start){return unsigned((hoshino::clock::qpc()-start)*1000000000ll/frequency);};
    auto audit=madi::bench::count([&] {
        for(unsigned i=0;i<ticks;++i) {
            // An authority-only displacement forces a real correction.
            if(i%97==0) {server->state().visible[0].x+=13;replay.visible[0].x+=13;}
            host->time={};
            auto start=hoshino::clock::qpc();
            auto ran=server->update(bus.now(),joined);
            combined[i]=elapsed(start);
            auto t=server->current_tick();
            auto used=server->inputs_at(t);
            if(ran!=1 || !used){ok=false;return;}
            for(unsigned j=0;j<n;++j) if((*used)[j].action && (*used)[j]!=sample(j,t)) ok=false;
            simulation[i]=unsigned(host->time[0]*1000000000ull/frequency);
            net[i]=combined[i]-simulation[i];
            G::step(replay,*used,t);
            ok &= replay==server->state();
            start=hoshino::clock::qpc();
            for(unsigned j=0;j<n;++j) {
                auto& c=clients[j];
                auto old=c.stats();
                peers[j].time={};
                sample_local(c);
                auto dt=unsigned(peers[j].time[1]*1000000000ull/frequency);
                prediction[i]+=unsigned(peers[j].time[2]*1000000000ull/frequency);
                auto depth=c.stats().resimulated_ticks-old.resimulated_ticks;
                if(depth) {
                    if(&c==clients.data()) correction.push_back(dt);
                    ++m.corrections;m.replayed+=depth;
                    m.max_depth=std::max(m.max_depth,depth);
                }
                m.mispredictions+=c.stats().mispredictions-old.mispredictions;
                if constexpr(!shares_inputs<G>) ok &= !c.current().private_activations;
            }
            client_cost[i]=elapsed(start);
            bus.advance(usec{period});
        }
    });
    if(!audit || !audit->allocations_tracked || audit->allocations || !ok || correction.empty()) return false;
    for(auto& c:clients) if(!c.ready() || c.stats().desyncs || c.stats().malformed) return false;
    m.cycles=audit->thread_cycles;m.switches=audit->context_switches;m.allocations=audit->allocations;
    m.bytes=total()-before;m.payload=server->stats().snapshot_bytes-initial.snapshot_bytes;
    m.snapshots=server->stats().snapshots_sent-initial.snapshots_sent;
    m.pressure=server->stats().send_errors-initial.send_errors;
    m.missing=server->stats().inputs_missing-initial.inputs_missing;
    m.stale=server->stats().inputs_late-initial.inputs_late;
    m.combined.collect(combined);m.simulation.collect(simulation);m.clients.collect(client_cost);
    m.correction.collect(correction);m.network.collect(net);m.prediction.collect(prediction);
    m.hash=state_hash128(std::as_bytes(std::span{&replay,1}));
    return ok && m.mispredictions && replay.private_activations && !bus.stats().overflow &&
        (path!=5 || bus.stats().partition_drops);
}
}
