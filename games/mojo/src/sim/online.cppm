export module mojo.online;
import std;
import sunna;
import hoshino;
import mojo.coop;
import mojo.input;
import mojo.assets;
import norma;
import doro;

export namespace mojo::online {
// Co-op deviation: the room lookup password, pinned key and admission ticket
// are independent. The rendezvous service sees only the lookup value.
using proof=std::array<std::byte,16>;
struct [[=sunna::wire{}]] invite_payload {
    sunna::address address{}; // optional direct IPv6
    sunna::public_key key{};
    proof ticket{};
    sunna::nat::ip ipv4{};
    std::uint64_t fingerprint{};
    proof password{};
};
static_assert(sunna::wire_type<invite_payload>);
struct invite : invite_payload {
    static constexpr std::wstring_view prefix=L"mojo2-";
    static constexpr unsigned length=prefix.size()+2*sizeof(invite_payload);
    sunna::address target() const noexcept {return sunna::nat::route{{},ipv4}.decode();}
    std::array<wchar_t,length> encode() const noexcept {
        std::array<wchar_t,length> text{};
        auto p=std::ranges::copy(prefix,text.begin()).out;
        for(auto byte:std::as_bytes(std::span{static_cast<const invite_payload*>(this),1})) {
            constexpr auto hex=L"0123456789abcdef";
            *p++=hex[unsigned(byte)>>4];*p++=hex[unsigned(byte)&15];
        }
        return text;
    }
    static std::optional<invite> decode(std::wstring_view s) noexcept {
        constexpr std::wstring_view spaces=L" \t\r\n";
        auto first=s.find_first_not_of(spaces);
        if(first==s.npos) return {};
        s=s.substr(first,s.find_last_not_of(spaces)-first+1);
        if(s.size()!=length || !s.starts_with(prefix)) return {};
        unsigned pos=prefix.size();
        bool good=true;
        auto digit=[&]() {
            wchar_t c=s[pos++];
            if(c>=L'0' && c<=L'9') return int(c-L'0');
            if(c>=L'a' && c<=L'f') return int(c-L'a'+10);
            if(c>=L'A' && c<=L'F') return int(c-L'A'+10);
            good=false;return 0;
        };
        invite v;
        for(auto &byte:std::as_writable_bytes(std::span{static_cast<invite_payload*>(&v),1})) {
            auto hi=digit();byte=std::byte((hi<<4)|digit());
        }
        auto &a=v.address;
        if(a!=sunna::address{}) {
            if(a.family!=sunna::address_family::ipv6 || a.port!=38462 || a.reserved) return {};
            if((a.ip[0]&0xe0)!=0x20 && (a.ip[0]&0xfe)!=0xfc && a!=sunna::address::loopback_v6(a.port)) return {};
        }
        if(!good || (v.ipv4==sunna::nat::ip{} ? !a.port : !sunna::nat::unicast(v.target()))) return {};
        return v;
    }
};
// Co-op deviation: accept inputs only for their generation, including latched taps.
// Campaign steering is world-space. Golf sends stick and aim yaw, keeping cameras local.
inline constexpr unsigned campaign_buttons=pc::boost|pc::brake;
inline constexpr unsigned golf_buttons=campaign_buttons|pc::left|pc::right|pc::scorecard;
struct [[=sunna::wire{}]] controls {
    std::uint16_t held{},pressed{};
    std::array<std::uint8_t,2> golf_axes{128,128};
    std::uint16_t golf_yaw{};
    std::uint8_t cancel_swing{};
    std::array<std::uint8_t,3> reserved{};
    float x{},y{};
    bool operator==(const controls &) const=default;
    bool valid_for(bool golf) const noexcept {
        if(reserved!=decltype(reserved){} || ((held|pressed)&~(golf?golf_buttons:campaign_buttons))) return false;
        if(golf) return x==0 && y==0 && golf_yaw<36000 && cancel_swing<=1;
        return !golf_yaw && !cancel_swing && golf_axes[0]==128 && golf_axes[1]==128 &&
            x>=-1.000001f && x<=1.000001f && y>=-1.000001f && y<=1.000001f && x*x+y*y<=1.00001f;
    }
    // Latch one-sample golf strokes through neutral samples in the same tick, then clear them.
    static bool stroke(std::uint8_t y) noexcept {return sim::axis(y)<-.9f;}
    controls held_only() const noexcept {
        controls out{.held=held,.golf_axes=golf_axes,.golf_yaw=golf_yaw,.x=x,.y=y};
        if(stroke(golf_axes[1])) out.golf_axes={128,128};
        return out;
    }
    void accumulate(controls next) noexcept {
        next.pressed|=pressed;
        next.cancel_swing|=cancel_swing;
        if(stroke(golf_axes[1]) && !stroke(next.golf_axes[1])) next.golf_axes=golf_axes;
        *this=next;
    }
};
static_assert(sizeof(controls)==20);
inline controls resolve(input_packet p,float yaw,bool steering) noexcept {
    if(!steering) return {};
    controls out{.held=std::uint16_t(p.held&campaign_buttons),.pressed=std::uint16_t(p.pressed&campaign_buttons)};
    auto v=sim::stick(p);
    if(v.x || v.y) {
        auto d=sim::direction(yaw);
        float scale=1.f/std::max(1.f,std::sqrt(v.x*v.x+v.y*v.y));
        out.x=(v.x*d.x-v.y*d.y)*scale;
        out.y=(v.x*d.y+v.y*d.x)*scale;
    }
    return out;
}
inline controls resolve_golf(input_packet p,float yaw,bool steering) noexcept {
    if(!steering) return {};
    auto angle=sim::wrap(yaw);
    auto centidegrees=static_cast<unsigned>(std::lround(angle*100.f))%36000u;
    return {.held=std::uint16_t(p.held&golf_buttons),.pressed=std::uint16_t(p.pressed&golf_buttons),
            .golf_axes={p.axes[0],p.axes[1]},.golf_yaw=std::uint16_t(centidegrees),
            .cancel_swing=p.cancel_swing};
}
struct [[=sunna::wire{}]] intent {
    controls pad{};
    unsigned generation{};
};
using pose=sim::cooperative::state;

struct game {
    using input=intent;
    using state=pose;
    static constexpr auto disclosure=sunna::input_disclosure::shared;
    // Co-op deviation: reject peers that discard Golf commands before the
    // authority sees them. Both input history and disclosures can span stages.
    static constexpr unsigned input_contract=10;
    static constexpr bool replay_elision_safe=true;
    static bool valid_input(const input &p) noexcept {
        return p.pad.valid_for(false) || p.pad.valid_for(true);
    }
    static input continue_input(input p) noexcept {p.pad=p.pad.held_only();return p;}
    static unsigned baseline(const state &s) noexcept {return s.generation;}
    [[=hoshino::pure]] static void step(state &s,std::span<const input> in,sunna::tick) noexcept {
        std::array<input_packet,sim::players> accepted{};
        std::array<sim::point,sim::players> movement{};
        bool golf=campaign::golf(s.stage());
        for(unsigned i=0;i<accepted.size();++i)
            if(in[i].generation==s.generation && (s.active&(1u<<i)) && in[i].pad.valid_for(golf)) {
                auto &p=in[i].pad;
                if(golf) {
                    // Co-op deviation: keep cameras local and send the active golfer's stick and aim yaw.
                    if(i==s.world.golf.player) s.world.yaw=float(p.golf_yaw)*.01f;
                    accepted[i]={.held=p.held,.pressed=p.pressed,
                        .axes={p.golf_axes[0],p.golf_axes[1],128,128},.cancel_swing=p.cancel_swing};
                } else {
                    accepted[i]={.held=p.held,.pressed=p.pressed};
                    movement[i]={p.x,p.y,0};
                }
            }
        s.advance(accepted,movement,s.pending);
        s.pending={};
        if(s.active) s.history[s.world.tick%8]=s.events;
    }
};
// Co-op deviation: a single authority receives both direct IPv6 and punched
// IPv4. RIO retains ownership of each socket across all connection phases.
struct rendezvous_config {
    sunna::nat::service server{{MOJO_RENDEZVOUS_HOST}, MOJO_RENDEZVOUS_PORT};
    bool check_echo{};
};
inline proof lookup(proof password) noexcept {
    constexpr std::string_view domain="mojo/rndv/1";
    return sunna::cmac128{password}(std::as_bytes(std::span{domain}));
}
using transport=sunna::nat::dual_stack;
using host=sunna::host<transport,sunna::security::aes128_gcm>;
using authority=sunna::server_session<game,host>;
using predictor=sunna::client_session<game,host>;
inline constexpr sunna::session_config settings{.max_players=sim::players,.history=128,
    .max_catch_up=1,.correction=sunna::reconciliation::exact,.comparison_budget=2u<<20,
    .cadence={tick_rate,1},.retain_debt=true,.manual_admission=true,.prediction_window=8};
struct [[=sunna::wire{}]] transition {
    unsigned generation{},stage{},tick{};
};
// Co-op deviation: wait for the reliable commit and its tick. Golf holes share a
// generation, so match the round instead of pinning both views to the first hole.
[[=hoshino::pure]] constexpr bool displayable(const transition &committed,const pose &s,sunna::tick seen) noexcept {
    auto stage=s.world.goal.stage;
    bool same=s.world.flow==sim::phase::title || committed.stage==stage ||
        (campaign::golf(committed.stage) && campaign::golf(stage));
    return committed.generation==s.generation && same && seen>=committed.tick;
}
struct admission {
    transition committed{};
    // Co-op deviation: backpressure must not move the first usable tick
    // for this generation while either peer waits for its reliable commit.
    void observe(const pose &s,sunna::tick tick) noexcept {
        if(s.active && committed.generation!=s.generation)
            committed={s.generation,s.stage(),tick};
    }
    std::array<sunna::peer_id,sim::players> peers{};
    std::array<unsigned,sim::players> sent{};
    authority *server{};
    std::array<proof,sim::players> tokens{};
    unsigned used{};
    bool closed{};
    // Co-op deviation: keep distinct reliable actions when a burst of
    // messages arrives before the next 60 Hz step.
    std::array<hoshino::spsc<sim::decision,64>,sim::players> choices{};
    void stage(auto &authority) noexcept {
        for(unsigned i=0;i<sim::players;++i) {
            sim::decision d{};
            if(!choices[i].peek(d)) continue;
            authority.edit_state([&](pose &s) noexcept {
                if(s.pending[i].kind!=sim::action::none) return;
                choices[i].drop();
                if(s.generation==d.generation && (s.active&(1u<<i))) s.pending[i]=d;
            });
        }
    }
};
namespace commands {
// Co-op deviation: only admitted peers submit final actions. A reliable
// ordered channel keeps a click intact even when movement samples are lost.
[[=sunna::rpc{.delivery=sunna::proto::delivery::reliable_ordered,.channel=1}]]
void decide(admission &room,sunna::peer_id peer,const sim::decision &d) noexcept {
    if(!room.closed || d.kind==sim::action::none || d.kind>sim::action::end_run) return;
    for(unsigned i=0;i<sim::players;++i) if(room.peers[i]==peer) {
        // Excess messages cannot displace an earlier choice or the other slot.
        (void)room.choices[i].push_one(d);
        return;
    }
}

[[=sunna::rpc{.delivery=sunna::proto::delivery::reliable_ordered,.channel=1}]]
void identify(admission &room,sunna::peer_id peer,const proof &value) noexcept {
    if(!room.server || room.closed) return;
    for(unsigned i=0;i<sim::players;++i) {
        if((room.used&(1u<<i)) || value!=room.tokens[i]) continue;
        if(room.server->admit(peer,i)) {
            room.peers[i]=peer;
            room.used|=1u<<i;
            room.tokens[i]={};
        }
        return;
    }
}
// Co-op deviation: boards are preloaded before admission, so a reliable
// commit and matching fresh baseline suffice without a user-ready stage.
[[=sunna::rpc{.delivery=sunna::proto::delivery::reliable_ordered,.channel=1}]]
void enter(admission &client,const transition &next) noexcept {
    if(!client.server && next.generation>client.committed.generation && next.stage<campaign::boards)
        client.committed=next;
}
}
template<class H> using binding=sunna::rpc_binding<^^commands,admission,H>;
using protocol=binding<host>;
enum class status {idle,connecting,registering,waiting,connected,running,failed};
struct frame {
    // Co-op deviation: transfer corrected ticks together so presentation can
    // rebuild transient particles from the last confirmed checkpoint.
    pose confirmed{};
    std::array<pose,settings.prediction_window> suffix{};
    unsigned count{};
    sunna::presentation_interval clock{};
    const pose &at(unsigned i) const noexcept {return i?suffix[i-1]:confirmed;}
    sunna::tick tick{};
    unsigned slot{};
    void assign(const frame &from) noexcept {
        confirmed=from.confirmed;
        count=from.count;
        std::ranges::copy_n(from.suffix.begin(),count,suffix.begin());
        clock=from.clock;tick=from.tick;slot=from.slot;
    }
};
// Co-op deviation: publish only initialized predictions. The producer owns
// the next free slot until push, the consumer owns the oldest until drop.
template<unsigned N> class frame_queue {
    std::array<frame,N> slots{};
    hoshino::spsc<unsigned,N> ready{};
public:
    bool push_one(const frame &f) noexcept {
        if(ready.available()==N) return false;
        auto index=unsigned(ready.sequence()%N);
        slots[index].assign(f);
        return ready.push_one(index);
    }
    bool pop(frame &f) noexcept {
        unsigned index{};
        if(!ready.peek(index)) return false;
        f.assign(slots[index]);
        ready.drop();
        return true;
    }
private:
    static void produce(frame_queue &q) noexcept {(void)q.push_one(frame{});}
    static void consume(frame_queue &q) noexcept {frame f{};(void)q.pop(f);}
public:
    static consteval bool check_handoff() {
        return hoshino::shared_access(^^produce,^^consume,{^^frame_queue::ready,^^frame_queue::slots});
    }
};
static_assert(frame_queue<64>::check_handoff());
// Co-op deviation: solo is frame driven. Keep both equal-window predictors
// and the authority on a service worker so VSync cannot stall the network.
class session {
    const sim::board *seed_board{};
    std::optional<host> listener,endpoint;
    std::optional<authority> server;
    std::optional<predictor> client;
    sunna::peer_id remote{};
    admission room{},received{};
    proof local{};
    hoshino::spsc<sim::decision,64> decisions;
    struct sample { unsigned generation; online::controls pad; sunna::usec time; };
    hoshino::spsc<sample,256> controls;
    frame_queue<64> frames;
    hoshino::spsc<sim::World,2> launch;
    std::atomic<unsigned> desired_help{2};
    unsigned applied_help{2};
    unsigned displayed{};
    std::jthread worker;
    invite published{};
    std::atomic<sunna::nat::ip> public_ip{};
    std::string_view issue{"SOCKET ERROR"};
    sunna::nat::phase previous{};
    sunna::usec started{},retry_at{};
    void trace(const transport &io) noexcept {
        auto phase=io.punch.state();
        if(previous==phase) return;
        previous=phase;
        auto attempts=io.punch.attempts();
        auto elapsed_us=(io.at-started).count();
        auto reason=io.punch.reason();
        doro::LOG!("Co-op rendezvous",owner,phase,attempts,elapsed_us,reason);
    }
    // Co-op deviation: admission and prediction clocks start after route selection.
    bool establish(std::stop_token stop,invite target,const rendezvous_config &config,bool allow_retry=true) noexcept {
        using enum sunna::nat::phase;
        auto &io=endpoint->endpoint();
        hoshino::clock::service_timer timer;
        auto pause=[&] {timer.wait(std::chrono::milliseconds(1));};
        auto destination=target.address;
        bool retry_mapping=false;
        if(io.v4) {
            io.punch.start_join(*io.v4,io.service_address,io.lan,lookup(target.password),target.target(),sunna::now());
            while(!stop.stop_requested()) {
                io.tick(sunna::now());
                io.receive([](sunna::datagram_view) noexcept {},64);
                trace(io);
                if(!io.flush()) break;
                if(io.punch.state()==connected) {destination=io.punch.peer_endpoint();break;}
                if(io.punch.state()==failed) {
                    using enum sunna::nat::failure;
                    retry_mapping=io.punch.reason()==unreachable;
                    issue=match(io.punch.reason()) -> std::string_view {
                        case missing => "ROOM MISSING";
                        case timeout => "SERVER TIMEOUT";
                        case unreachable => "NAT BLOCKED";
                        case invalid_host => "INVALID INVITE";
                        case _ => "SOCKET ERROR";
                    };
                    break;
                }
                pause();
            }
        }
        while(!stop.stop_requested() && destination.port) {
            bool direct6=destination.family==sunna::address_family::ipv6;
            if(direct6 && !io.v6) break;
            auto id=endpoint->connect(destination,sunna::now());
            if(!id) return false;
            remote=*id;
            if(issue=="SOCKET ERROR") issue="HOST TIMEOUT";
            bool retry=false;
            sunna::usec echo_deadline{};
            while(!stop.stop_requested()) {
                io.tick(sunna::now());
                endpoint->service(io.at,[&](const sunna::host_event &e) noexcept {
                    match (e) {
                    case {sunna::connect_failed_event: const auto &f} => {
                        auto why=f.why;
                        doro::WARN!("Co-op handshake",direct6,why);
                        if(why==sunna::error::protocol_mismatch) issue="VERSION MISMATCH";
                        if(why==sunna::error::untrusted_server) issue="STALE INVITE";
                        retry=why==sunna::error::handshake_timeout;
                    }
                    case _ => {}
                    }
                });
                if(!endpoint->flush(io.at)) break;
                if(endpoint->connected(remote)) {
                    // The opt-in live check waits for Sunna's sealed keepalive
                    // round trip on this socket before sending the admission RPC.
                    if(config.check_echo) {
                        if(!echo_deadline.count()) echo_deadline=io.at+sunna::usec{1500000};
                        auto stats=endpoint->stats(remote);
                        if(!stats || io.at>=echo_deadline) {issue="PING TIMEOUT";return false;}
                        if(!stats->pongs_received) {pause();continue;}
                        doro::LOG!("Co-op encrypted ping/pong passed");
                    }
                    auto elapsed_us=(io.at-started).count();
                    doro::LOG!("Co-op route",direct6,elapsed_us);
                    ipv4_connected=!direct6;
                    return true;
                }
                if(!endpoint->remote(remote)) {
                    if(!retry) return false;
                    break;
                }
                pause();
            }
            if(direct6) break;
            destination=target.address;
        }
        // Retry a blocked UDP mapping on a fresh port only after IPv6 fallback and before sending a handshake or ticket.
        if(allow_retry && retry_mapping && !stop.stop_requested() && !endpoint->remote(remote) && io.open4(config.server)) {
            doro::LOG!("Co-op retry IPv4");
            issue="SOCKET ERROR";
            target.address={};
            return establish(stop,target,config,false);
        }
        return false;
    }
    sunna::result<void> setup(const sim::board &board,invite target,bool loopback,const rendezvous_config &config4,
               std::stop_token stop) {
        started=sunna::now();
        auto config=sunna::host_config_for<game,protocol::fingerprint>(settings,{.max_peers=sim::players+2})??;
        game::state seed{};seed_board=seed.level=&board;
        transport io{};
        if(owner) {
            transport incoming{};
            auto address=loopback?sunna::address::loopback_v6(38462):sunna::local_ipv6(38462).value_or(sunna::address{});
            if(address.port && !incoming.open6(loopback?address:sunna::address::any_v6(38462))) address={};
            if(!loopback && incoming.open4(config4.server,38462)) {
                sunna::fill_random(published.password)??;
                incoming.punch.start_host(*incoming.v4,incoming.service_address,incoming.lan,lookup(published.password),sunna::now());
            } else if(!address.port) return std::unexpected(sunna::error::address_unavailable);
            sunna::fill_random(std::as_writable_bytes(std::span(room.tokens)))??;
            auto local_route=incoming.v4?sunna::address::loopback_v4(incoming.local_address().port):
                                          sunna::address::loopback_v6(38462);
            listener.emplace(host::open(std::move(incoming),config)??);
            server.emplace(authority::open<protocol::fingerprint>(*listener,settings,seed)??);
            room.server=&*server;
            published.address=address;published.key=listener->identity();published.ticket=room.tokens[1];
            published.fingerprint=config.fingerprint;
            if(local_route.family==sunna::address_family::ipv4) state.store(status::registering,std::memory_order_release);
            target={local_route,listener->identity(),room.tokens[0]};
            if(local_route.family==sunna::address_family::ipv4) {
                io.v4.emplace(sunna::rio_endpoint::open({.bind=sunna::address::loopback_v4(0)})??);
            } else io.open6(sunna::address::any_v6(0))??;
        } else {
            if(target.fingerprint!=config.fingerprint) {issue="VERSION MISMATCH";return std::unexpected(sunna::error::protocol_mismatch);}
            if(target.ipv4!=sunna::nat::ip{}) (void)io.open4(config4.server);
            if(target.address.port) (void)io.open6(sunna::address::any_v6(0));
            if(!io.v4 && !io.v6) return std::unexpected(sunna::error::address_unavailable);
        }
        local=target.ticket;
        config.accept_incoming=false;config.server_key=target.key;
        if(config4.check_echo) config.peer.keepalive=sunna::usec{20000};
        endpoint.emplace(host::open(std::move(io),config)??);
        if(owner) remote=endpoint->connect(target.address,sunna::now())??;
        else if(!establish(stop,target,config4)) return std::unexpected(sunna::error::not_connected);
        issue="LINK LOST";
        auto options=settings;
        if(owner || target.address==sunna::address::loopback_v6(38462) ||
           (target.address.port && sunna::local_ipv6(38462).value_or(sunna::address{})==target.address))
            options.input_lead=0;
        client.emplace(predictor::open<protocol::fingerprint>(*endpoint,remote,options,seed)??);
        return {};
    }
    bool registration(sunna::usec at) noexcept {
        using enum sunna::nat::phase;
        auto &io=listener->endpoint();
        if(!io.v4) return true;
        trace(io);
        auto &p=io.punch;
        // Admission is single use. Stop refreshing the public listing even
        // when IPv6 won and the IPv4 room was still waiting for a join.
        if(room.closed || server->players()==sim::players) {
            if(p.state()!=connected && p.state()!=idle) p.reset();
            return true;
        }
        if(p.state()==waiting && p.public_endpoint().port)
            public_ip.store(sunna::nat::route::encode(p.public_endpoint()).host);
        if(p.state()==connected && !retry_at.count()) retry_at=at+sunna::usec{6000000};
        if(p.state()==failed && !p.public_endpoint().port) {
            public_ip.store({});
            if(!published.address.port) {
                issue=p.reason()==sunna::nat::failure::socket?"SOCKET ERROR":"SERVER TIMEOUT";
                return false;
            }
            return true;
        }
        // A failed guest must not destroy the host's save selection or private player.
        if(p.state()==failed || (retry_at.count() && at>=retry_at)) {
            retry_at={};
            p.start_host(*io.v4,io.service_address,io.lan,lookup(published.password),at);
        }
        return true;
    }
    void run(std::stop_token stop) noexcept {
        defer {
            if(endpoint->connected(remote)) {
                (void)endpoint->disconnect(remote,0);
                (void)endpoint->flush(sunna::now());
            }
            if(listener) {
                for(auto peer:room.peers) if(listener->connected(peer)) (void)listener->disconnect(peer);
                (void)listener->flush(sunna::now());
            }
            state=status::failed;
        };
        auto start=sunna::now();
        std::array<sunna::usec,sim::players+2> deadlines{};
        std::array<sunna::peer_id,sim::players+2> pending{};
        bool sent=false,playing=false,lost=false;
        sunna::tick last{},seen{},published{};
        hoshino::clock::service_timer timer;
        frame next{};
        auto &confirmed=next.confirmed;
        confirmed.level=seed_board;
        for(auto &prediction:next.suffix) prediction.level=seed_board;
        online::controls held{};
        auto receive=[&](const auto &event) noexcept {
            if constexpr(std::same_as<std::remove_cvref_t<decltype(event)>,sunna::host_event>) {
                match (event) {
                case {sunna::connected_event: const auto &c} => {
                    if(room.closed) (void)listener->disconnect(c.peer);
                    else {
                        pending[c.peer.slot]=c.peer;
                        deadlines[c.peer.slot]=listener->now()+sunna::usec{5000000};
                    }
                }
                case {sunna::message_event: const auto &m} if (m.channel==1) => {
                    if(playing && std::ranges::contains(room.peers,m.peer)) {
                        (void)protocol::dispatch(room,m.peer,m.channel,m.bytes);
                        room.stage(*server);
                    } else if(pending[m.peer.slot]==m.peer) {
                        (void)protocol::dispatch(room,m.peer,m.channel,m.bytes);
                        if(!std::ranges::contains(room.peers,m.peer)) (void)listener->disconnect(m.peer);
                        pending[m.peer.slot]={};
                    }
                }
                case _ => {}
                }
            } else if constexpr(std::same_as<std::remove_cvref_t<decltype(event)>,sunna::player_left>) {
                // Co-op deviation: departing guests disappear without ending the
                // campaign. Admission stays closed until a new lobby is created.
                if(!playing || !event.slot) {
                    issue=event.slot?"GUEST LEFT":"LOCAL DISCONNECT";
                    lost=true;
                }
                else server->edit_state([&](auto &s) noexcept {s.active&=~(1u<<event.slot);});
            }
        };
        while(!stop.stop_requested()) {
            auto at=sunna::now();
            endpoint->endpoint().tick(at);
            if(server) {
                listener->endpoint().tick(at);
                sim::World first{};
                if(!playing && server->players()==sim::players && launch.pop(first)) {
                    room.closed=playing=true;
                    server->edit_state([&](auto &s) noexcept {s.begin(first,(1u<<sim::players)-1);});
                }
                // Co-op deviation: consume local host policy on the authority worker only.
                // Updating skip_help affects future entries, never the current prompt.
                auto help=desired_help.load(std::memory_order_relaxed);
                if(playing && help<2 && applied_help!=help) {
                    server->edit_state([&](auto &s) noexcept {s.world.skip_help=!help;});
                    applied_help=help;
                }
                room.stage(*server);
                server->update(at,receive);
                if(!registration(at)) break;
                for(unsigned i=0;i<pending.size();++i) if(pending[i]!=sunna::peer_id{} && at>=deadlines[i]) {
                    (void)listener->disconnect(pending[i]);pending[i]={};
                }
                const auto &s=std::as_const(*server).state();
                room.observe(s,server->current_tick());
                protocol tx(*listener);
                for(unsigned i=0;i<sim::players;++i)
                    if((s.active&(1u<<i)) && room.sent[i]!=s.generation &&
                       tx.send_enter(room.peers[i],room.committed))
                        room.sent[i]=s.generation;
                if(!server->status() || lost) break;
            }
            sim::decision d{};
            if(decisions.peek(d) && (d.generation!=confirmed.generation || protocol(*endpoint).send_decide(remote,d)))
                decisions.drop();
            client->update_with_inputs(at,[&](const sunna::host_event &event) noexcept {
                match (event) {
                case {sunna::message_event: const auto &m} if (m.peer==remote && m.channel==1) =>
                    (void)protocol::dispatch(received,m.peer,m.channel,m.bytes);
                case {sunna::connect_failed_event: const auto &f} if (f.peer==remote) => {
                    auto why=f.why;
                    doro::WARN!("Co-op handshake failed",owner,why);
                    issue=owner?"LOCAL HANDSHAKE":"HOST TIMEOUT";
                    lost=true;
                }
                case {sunna::disconnected_event: const auto &d} if (d.peer==remote) => {
                    auto cause=d.cause;
                    doro::WARN!("Co-op disconnect",owner,cause);
                    if(owner) issue="LOCAL DISCONNECT";
                    else if(cause==sunna::disconnect_cause::timed_out) issue="HOST TIMEOUT";
                    lost=true;
                }
                case _ => {}
                }
            },[&](sunna::tick,sunna::usec deadline) noexcept {
                sample s{};
                while(controls.peek(s) && s.time<=deadline) {
                    controls.drop();
                    if(s.generation==confirmed.generation) held.accumulate(s.pad);
                }
                return intent{std::exchange(held,held.held_only()),confirmed.generation};
            });
            if(!sent && endpoint->connected(remote)) {
                protocol tx(*endpoint);
                sent=bool(tx.send_identify(remote,local));
            }
            if(!client->status() || lost) break;
            if(!client->ready() && at-start>sunna::usec{10000000}) {
                issue="ADMISSION TIMEOUT";
                break;
            }
            if(client->ready()) {
                if(client->server_tick()!=seen) {
                    auto generation=confirmed.generation;
                    auto t=client->copy_confirmed(confirmed);
                    if(!t) break;
                    if(confirmed.generation!=generation) held={};
                    seen=*t;
                    if(server) {
                        auto &host_state=std::as_const(*server).state();
                        if(host_state.generation==confirmed.generation) {
                            confirmed.world.mods.total_ms=host_state.world.mods.total_ms;
                            confirmed.world.mods.world_ms=host_state.world.mods.world_ms;
                        }
                    }
                }
                if(!confirmed.active) {
                    if(!owner || server->players()==sim::players) state=status::connected;
                    else state=listener->endpoint().punch.state()==sunna::nat::phase::registering?
                        status::registering:status::waiting;
                }
                else if(displayable(received.committed,confirmed,seen)) {
                    state=status::running;
                    // An authoritative correction can change both interpolation
                    // endpoints without moving the prediction clock.
                    if(client->current_tick()!=last || seen!=published) {
                        next.tick=seen;
                        next.slot=client->slot();
                        next.clock=client->interval();
                        next.count=client->current_tick()-seen;
                        for(unsigned i=0;i<next.count;++i) {
                            if(!client->copy_prediction(seen+i+1,next.suffix[i])) {
                                return;
                            }
                        }
                        if(frames.push_one(next)) {
                            last=client->current_tick();
                            published=seen;
                        }
                    }
                }
            }
            auto now=sunna::now();
            auto due=client->interval().next;
            if(!client->ready() || (due<=now && client->current_tick()-seen>=settings.prediction_window))
                due=now+sunna::usec{1000};
            if(due>now) timer.wait(std::chrono::microseconds(std::min(sunna::usec{1000},due-now).count()));
        }
    }
public:
    bool owner{};
    bool ipv4_connected{};
    invite offer() const noexcept {
        if(state.load(std::memory_order_acquire)==status::connecting) return {};
        auto v=published;v.ipv4=public_ip.load();return v;
    }
    std::string_view error() const noexcept {return issue;}
    std::atomic<status> state{status::connecting};
    session(const sim::board &board,std::optional<invite> guest={},bool loopback=false,rendezvous_config config4={}):owner(!guest) {
        worker=std::jthread([this,&board,guest,loopback,config4](std::stop_token stop) noexcept {
            defer { finished=true; };
            if(setup(board,guest.value_or(invite{}),loopback,config4,stop)) run(stop);
            else state=status::failed;
        });
    }
    // Co-op deviation: let the title keep presenting while a cancelled worker drains.
    std::atomic<bool> finished{};
    void cancel() noexcept {worker.request_stop();}
    ~session() {if(worker.joinable()){worker.request_stop();worker.join();}}
    bool decide(sim::decision d) noexcept {return decisions.push_one(d);}
    bool submit(online::controls p) noexcept {return controls.push_one({displayed,p,sunna::now()});}
    void stage_help(unsigned value) noexcept {
        if(owner && desired_help.load(std::memory_order_relaxed)!=value)
            desired_help.store(value,std::memory_order_relaxed);
    }
    bool start(const sim::World &w) noexcept {
        return owner && state==status::connected && w.goal.stage<campaign::boards && launch.push_one(w);
    }
    bool poll(frame &f) noexcept {if(!frames.pop(f)) return false;displayed=f.confirmed.generation;return true;}
private:
    // The service worker drains decisions and controls and publishes frames; the render thread
    // queues decisions and controls, takes frames and alone writes the displayed generation.
    static void network(session &s) noexcept {
        sim::decision d{};
        if(s.decisions.peek(d)) s.decisions.drop();
        sample c{};
        if(s.controls.peek(c)) s.controls.drop();
        (void)s.frames.push_one(frame{});
    }
    static void render(session &s) noexcept {
        (void)s.decide(sim::decision{});
        (void)s.submit(online::controls{});
        frame f{};
        (void)s.poll(f);
    }
public:
    static consteval bool check_handoff() {
        return hoshino::shared_access(^^network,^^render,{^^session::decisions,^^session::controls,^^session::frames},
                                      {},{^^session::displayed});
    }
};
[[=std::meta::effects::at_end]] static_assert(session::check_handoff());
}
