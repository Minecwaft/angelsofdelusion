export module mojo.traffic;
import std;
import hoshino;
import madi.bench;
import sunna;
import sunna_fixture.meter;
import mojo.input;
import mojo.coop;
import mojo.online;
import mojo.stage;

export namespace mojo::traffic {
using G=online::game;
using layout=sunna::replicated_layout<G::state>;
using image=std::array<std::byte,layout::bytes>;
using meter=sunna_tests::meter<3>;
using transport=sunna::host<meter::endpoint,sunna::security::aes128_gcm>;
// Lossless for canonical resolve/resolve_golf samples. The batch supplies
// generation and mode. Keep float bits, including negative zero.
constexpr unsigned mask=pc::left|pc::right|pc::boost|pc::brake|pc::scorecard;
static_assert(std::popcount(mask)==5);
[[=hoshino::pure]] constexpr unsigned compact(const online::controls &p,bool golf,std::byte *out) noexcept {
    if(golf) {
        auto flags=std::uint16_t(std::bit_compress(unsigned(p.held),mask) |
            std::bit_compress(unsigned(p.pressed),mask)<<5 | unsigned(p.cancel_swing)<<10);
        std::memcpy(out,&flags,2);
        std::memcpy(out+2,p.golf_axes.data(),2);
        std::memcpy(out+4,&p.golf_yaw,2);
        return 6;
    }
    constexpr unsigned pad=pc::boost|pc::brake;
    out[0]=std::byte(std::bit_compress(unsigned(p.held),pad)|std::bit_compress(unsigned(p.pressed),pad)<<2);
    std::memcpy(out+1,&p.x,4);std::memcpy(out+5,&p.y,4);
    return 9;
}
[[=hoshino::pure]] inline online::controls expand(const std::byte *in,bool golf) noexcept {
    online::controls p{};
    if(golf) {
        std::uint16_t f{};
        std::memcpy(&f,in,2);
        p.held=std::bit_expand(unsigned(f),mask);p.pressed=std::bit_expand(unsigned(f>>5),mask);
        p.cancel_swing=(f>>10)&1;
        std::memcpy(p.golf_axes.data(),in+2,2);std::memcpy(&p.golf_yaw,in+4,2);
    } else {
        constexpr unsigned pad=pc::boost|pc::brake;
        unsigned f=std::to_integer<unsigned>(in[0]);
        p.held=std::bit_expand(f,pad);p.pressed=std::bit_expand(f>>2,pad);
        std::memcpy(&p.x,in+1,4);std::memcpy(&p.y,in+5,4);
    }
    return p;
}

// One existing tagged Sunna record per input. This intentionally pays for
// a generation on every sample. No agreement on the current stage is needed.
struct compact_game : G {
    // Sunna reflects the concrete declaration to check its effect summary.
    [[=hoshino::pure]] static void step(state &s,std::span<const input> in,sunna::tick t) noexcept {
        G::step(s,in,t);
    }
    static constexpr unsigned input_contract=9;
    static constexpr std::size_t normal_bytes=13;
    static constexpr std::size_t input_bytes(unsigned) noexcept {return normal_bytes;}
    static constexpr std::size_t input_bytes(const input &) noexcept {return normal_bytes;}
    static bool is_golf(const online::controls &p) noexcept {
        return p.golf_yaw || p.cancel_swing || p.golf_axes[0]!=128 || p.golf_axes[1]!=128 ||
            ((p.held|p.pressed)&(pc::left|pc::right|pc::scorecard));
    }
    [[=hoshino::pure]] static bool valid_input(const input &i) noexcept {
        const auto &p=i.pad;
        bool golf=is_golf(p);
        return p.valid_for(golf) && (!golf || !(std::bit_cast<unsigned>(p.x)|std::bit_cast<unsigned>(p.y)));
    }
    [[=hoshino::pure]] static void write_wire(std::span<std::byte> dst,const input &i,const input *) noexcept {
        std::memcpy(dst.data(),&i.generation,4);
        bool golf=is_golf(i.pad);
        if(golf) {dst[4]=std::byte{128};dst[11]=dst[12]=std::byte{};}
        compact(i.pad,golf,dst.data()+(golf?5:4));
    }
    [[=hoshino::pure]] static bool read_wire(std::span<const std::byte> src,input &i) noexcept {
        if(src.size()!=normal_bytes) return false;
        std::memcpy(&i.generation,src.data(),4);
        bool golf=src[4]==std::byte{128};
        if(golf?(src[6]>std::byte{7} || src[11]!=std::byte{} || src[12]!=std::byte{}):src[4]>std::byte{15})
            return false;
        i.pad=expand(src.data()+(golf?5:4),golf);
        return is_golf(i.pad)==golf;
    }
};
static_assert(sunna::tagged_input<compact_game>);
struct messages {
    std::uint64_t count{},bytes{},redundant{},recovery{},framing{};
    void add(std::size_t n,std::size_t input,bool full) noexcept {
        ++count;bytes+=n;
        if(input) redundant+=n-12-input;
        if(full) recovery+=n;
        auto delivery=full?sunna::proto::delivery::reliable_unordered:sunna::proto::delivery::sequenced;
        auto fragments=sunna::plan_frames(delivery,n).count;
        framing+=fragments*sunna::proto::frame_overhead(delivery,fragments>1);
    }
};
// Account at enqueue as well as at transmit. Supersession, retries and
// unfinished sends can make the two totals differ on an impaired link.
struct host : transport {
    messages out[3]{};
    std::size_t sample_bytes=sizeof(G::input);
    std::uint64_t rpc_bytes{};
    explicit host(transport &&h):transport(std::move(h)) {}
    static sunna::result<host> create(meter::endpoint e,const sunna::host_config &c) {
        return host(transport::open(e,c)??);
    }
    auto send(sunna::peer_id id,std::uint8_t ch,sunna::proto::delivery d,sunna::priority p,
              std::span<const std::byte> bytes) noexcept {
        auto r=transport::send(id,ch,d,p,bytes);
        if(r && ch==1) rpc_bytes+=bytes.size();
        else if(r) out[remote(id)->port].add(bytes.size(),ch==online::settings.input_channel?sample_bytes:0,
            d==sunna::proto::delivery::reliable_unordered);
        return r;
    }
    auto send_snapshot(sunna::peer_id id,std::uint8_t ch,std::span<const std::byte> bytes) noexcept {
        auto r=transport::send_snapshot(id,ch,bytes);
        if(r) out[remote(id)->port].add(bytes.size(),false,false);
        return r;
    }
};
enum class workload { idle, held, move, golf, buttons, local_buttons, stall, decisions };
struct trial {
    workload mode=workload::move;
    unsigned ticks=600, interval=1, depth=8;
    sunna::link_profile link{};
    unsigned button=pc::left;
    unsigned lead=online::settings.input_lead,gap_ms{};
};
struct result {
    meter traffic;
    sunna::bus_stats bus{};
    sunna::session_stats server{},guest{};
    std::array<sunna::peer_stats,2> peer{};
    messages app[3][3]{};
    unsigned confirmed{},checks{},max_lag{};
    std::uint64_t rpc_up{},rpc_down{};
    madi::bench::counts cost{};
    hoshino::hash128 hash{},applied{};
    unsigned p95_lag{},p99_lag{},wrong_input{},missed_presses{};
    bool ok{};
};
inline G::input sample(const trial &q,unsigned t,unsigned slot,unsigned generation) noexcept {
    input_packet p{};
    if(q.mode==workload::buttons || q.mode==workload::local_buttons || q.mode==workload::golf) {
        if(t%24==12 && ((slot==1 && q.mode==workload::buttons) || (slot==0 && q.mode==workload::local_buttons)))
            p.pressed=std::uint16_t(q.button);
        if(q.mode==workload::golf) {
            unsigned phase=(t+slot*17)%48;
            if(!phase) p.held=p.pressed=pc::boost;
            else if(phase<8) p.axes[1]=255;
            else if(phase==8) p.axes[1]=0;
            p.cancel_swing=t%127==41;
        }
        return {online::resolve_golf(p,float((slot*90+t)%360),true),generation};
    }
    if(q.mode!=workload::idle) p.axes={128,0,128,128};
    if(q.mode==workload::move) {
        if(t%64<2) p.pressed=pc::boost;
        if(t%64<10) p.held=pc::boost;
    }
    return {online::resolve(p,q.mode==workload::held?0.f:float((7*t+90*slot)%360),true),generation};
}

// Caller owns the four optional per-tick arrays. They are allocated and
// initialized before the sessions start. The first bucket includes admission.
template<class Game> result measure_session(const trial &q,const sim::board &b,std::span<unsigned> samples={}) {
    result r{};
    if(!q.ticks || (!samples.empty() && samples.size()!=4*q.ticks)) return r;
    if(!samples.empty()) for(unsigned n=1;n<=2;++n) {
        r.traffic.route[n][0].per_tick=samples.subspan((n-1)*2*q.ticks,q.ticks);
        r.traffic.route[0][n].per_tick=samples.subspan(((n-1)*2+1)*q.ticks,q.ticks);
    }
    const bool local=q.mode==workload::local_buttons;
    const bool golf=q.mode==workload::golf || q.mode==workload::buttons || local;
    auto w=sim::start(b,golf?campaign::count:0);
    w.flow=sim::phase::playing;
    if(golf) w.golf.players=2;
    G::state seed{}; seed.level=&b; seed.begin(w,3);
    auto cfg=online::settings;
    cfg.snapshot_interval=q.interval; cfg.input_redundancy=q.depth;
    cfg.input_lead=q.lead;
    auto config=sunna::host_config_for<Game>(cfg,{.max_peers=4});
    sunna::memory_bus bus({.seed=211,.max_nodes=3});
    if(!config || !bus.set_path(0,2,q.link)) return r;
    if(q.mode==workload::stall && !bus.partition(2,0,sunna::usec{2000000},sunna::usec{4500000})) return r;
    // Repeat identical outages by clock, independent of packet counts and sizes.
    if(q.gap_ms) for(unsigned ms=2070;ms<20000;ms+=3200)
        if(!bus.partition(2,0,sunna::usec{ms*1000},sunna::usec{(ms+q.gap_ms)*1000})) return r;
    auto h=host::create(r.traffic.bind(*bus.attach()),*config);
    if(!h) return r;
    config->server_key=h->identity();config->accept_incoming=false;
    auto a=host::create(r.traffic.bind(*bus.attach()),*config);
    auto z=host::create(r.traffic.bind(*bus.attach()),*config);
    auto server=sunna::server_session<Game,host>::open(*h,cfg,seed);
    if(!a || !z || !server) return r;
    if constexpr(sunna::tagged_input<Game>) a->sample_bytes=z->sample_bytes=Game::normal_bytes;
    auto remote=h->endpoint().local_address();
    auto id=z->connect(remote,bus.now());
    if(!id) return r;
    using client=sunna::client_session<Game,host>;
    auto guest=client::open(*z,*id,cfg,seed);
    if(!guest) return r;
    std::optional<client> owner;
    if(local) {
        if(!server->attach_local_player()) return r;
    } else {
        auto self=a->connect(remote,bus.now());
        cfg.input_lead=0;
        if(!self) return r;
        auto first=client::open(*a,*self,cfg,seed);
        if(!first) return r;
        owner.emplace(std::move(*first));
    }
    sunna::peer_id down{};
    bool ok=true;
    image bytes{};
    auto replay=seed;
    online::admission room{},received{};
    room.closed=true;
    using rpc=online::binding<host>;
    constexpr auto stride=sizeof(G::input)*sim::players;
    hoshino::lane_hasher applied(0,stride*q.ticks);
    std::vector<unsigned> lags(q.ticks);
    unsigned observed=0;
    madi::bench::scope scope;
    bool counting=false;
    for(unsigned i=0;i<q.ticks*7 && server->current_tick()<q.ticks && ok;++i) {
        r.traffic.tick=server->current_tick();
        if(!counting && r.traffic.tick==120) {
            if(!scope.start()) return r;
            counting=true;
        }
        auto steps=server->update_with_inputs(bus.now(),[&](const auto &e) noexcept {
            if constexpr(std::same_as<std::remove_cvref_t<decltype(e)>,sunna::host_event>) {
                if(auto c=std::get_if<sunna::connected_event>(&e)) {
                    if(c->remote.port==2) down=c->peer;
                    room.peers[c->remote.port-1]=c->peer;
                    ok &= bool(server->admit(c->peer,c->remote.port-1));
                } else if(auto m=std::get_if<sunna::message_event>(&e)) {
                    (void)rpc::dispatch(room,m->peer,m->channel,m->bytes);
                    room.stage(*server);
                    replay.pending=std::as_const(*server).state().pending;
                }
            }
        },[&](unsigned slot,unsigned t,sunna::usec) noexcept {return sample(q,t,slot,seed.generation);});
        if(steps) {
            auto tick=server->current_tick();
            auto in=server->inputs_at(tick);
            if(!in || steps!=1 || in->size_bytes()!=stride) return r;
            applied.feed(in->data(),stride);
            if(tick>120) {
                auto want=sample(q,tick,1,seed.generation);
                auto &got=(*in)[1];
                r.wrong_input+=want.generation!=got.generation || want.pad!=got.pad;
                r.missed_presses+=bool((want.pad.pressed & ~got.pad.pressed) ||
                                       (want.pad.cancel_swing && !got.pad.cancel_swing));
            }
            G::step(replay,*in,tick);
            layout::save(replay,bytes);
            ok &= server->hash_at(tick)==hoshino::state_hash128(bytes);
            if(q.mode==workload::decisions && tick==150) {
                // Exercise actual generated senders on a pre-admitted link.
                // The synthetic proof is intentionally ignored by a closed room.
                ok &= bool(rpc(*z).send_identify(*id,online::proof{}));
                ok &= bool(rpc(*h).send_enter(down,online::transition{seed.generation,0,tick}));
                ok &= bool(rpc(*z).send_decide(*id,sim::decision{seed.generation,sim::action::help}));
            }
        }
        auto update=[&](client &p,unsigned slot) noexcept {
            p.update_with_inputs(bus.now(),[&](const sunna::host_event &e) noexcept {
                if(auto m=std::get_if<sunna::message_event>(&e))
                    (void)rpc::dispatch(received,m->peer,m->channel,m->bytes);
            },[&](unsigned t) noexcept {
                return sample(q,t,slot,seed.generation);
            });
            if(!p.ready()) return;
            G::state confirmed{};confirmed.level=&b;
            auto tick=p.copy_confirmed(confirmed);
            if(!tick || *tick>server->current_tick()) {ok=false; return;}
            auto lag=server->current_tick()-*tick;
            if(slot) {
                r.max_lag=std::max(r.max_lag,lag);r.confirmed=*tick;
                if(steps) lags[observed++]=lag;
            }
            if(lag>=cfg.history) return;
            layout::save(confirmed,bytes);
            ok &= server->hash_at(*tick)==hoshino::state_hash128(bytes);
            ++r.checks;
        };
        if(owner) update(*owner,0);
        if(q.mode!=workload::stall || i<500 || i>=600) update(*guest,1);
        bus.advance(sunna::usec{3000});
    }
    if(counting) {
        auto audit=scope.stop();
        if(!audit || !audit->allocations_tracked) return r;
        r.cost=*audit;
    }
    if(server->current_tick()!=q.ticks) return r;
    r.applied=applied.finish();
    if(observed) {
        std::ranges::sort(std::span(lags).first(observed));
        r.p95_lag=lags[observed*95/100];r.p99_lag=lags[observed*99/100];
    }
    r.rpc_up=z->rpc_bytes;r.rpc_down=h->rpc_bytes;
    if(q.mode==workload::decisions) ok &= received.committed.tick==150;
    // End at a fixed authority tick. Drain datagrams in flight into the meter
    // without giving either client an extra prediction or generating replies.
    bus.advance(sunna::usec{5000000});
    for(auto *p:{&*h,&*a,&*z}) p->endpoint().receive([](const auto &) noexcept {},4096);
    r.server=server->stats(); r.guest=guest->stats(); r.bus=bus.stats();
    auto up=z->stats(*id),back=h->stats(down);
    if(!up || !back) return r;
    r.peer={*up,*back};
    r.app[0][1]=h->out[1];r.app[0][2]=h->out[2];
    r.app[1][0]=a->out[0];r.app[2][0]=z->out[0];
    layout::save(std::as_const(*server).state(),bytes);
    r.hash=hoshino::state_hash128(bytes);
    std::uint64_t sent=0,delivered=0;
    for(auto &row:r.traffic.route) for(auto &route:row) {
        ok &= route.balanced();
        sent+=route.accepted;delivered+=route.received;
    }
    r.ok=ok && sent==r.bus.sent && delivered==r.bus.delivered && !r.bus.overflow &&
        !r.cost.allocations && r.server.ticks==q.ticks && r.app[0][1].bytes+r.app[0][2].bytes==r.server.snapshot_bytes;
    return r;
}
// Instantiate both hot session graphs in their provider so effect analysis
// sees the complete codec. Consumers share the same two instantiations.
result measure(const trial &q,const sim::board &b,std::span<unsigned> samples={},bool packed=false) {
    return packed?measure_session<compact_game>(q,b,samples):measure_session<G>(q,b,samples);
}
}
