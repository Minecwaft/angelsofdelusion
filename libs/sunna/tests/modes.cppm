export module sunna_tests.modes;
import std;
import sunna;
import madi;
import madi.bench;

export namespace sunna_tests::turns {
struct Avatar {
    using state=int;
    using input=int;
    static void advance(int& x,int dx,std::uint64_t) noexcept { x+=dx; }
};
[[=madi::Suite{"modes","owner corrections replay only unacknowledged input and reject stale generations"}]]
void owner() {
    sunna::owner_prediction<Avatar,3> sim;
    sunna::stream_key me{8,2};
    madi::REQUIRE!(sim.bind(me,0,0) && sim.predict(2) && sim.predict(3) && sim.predict(4));
    madi::EXPECT!(!sim.predict(5) && !sim.reconcile({8,1},1,1) && sim.current()==9);
    madi::EXPECT!(sim.reconcile(me,1,1)==2 && sim.current()==8);
    madi::EXPECT!(!sim.reconcile(me,1,7) && sim.reconcile(me,7,4)==0 && sim.tick()==7);
}
[[=madi::Suite{"modes","ordered multi-megabyte bulk stream retries and checks the complete image"}]]
void bulk() {
    using T=sunna::bulk_transfer<8192>;
    T::sender tx;
    T::receiver rx;
    std::vector<std::byte> src(2097155),dst(src.size());
    for(unsigned i=0;i<src.size();++i) src[i]=std::byte(i*13);
    madi::REQUIRE!(tx.start(3,src) && rx.start(3,dst));
    auto blocked=[](const T::packet&) noexcept -> sunna::result<void> {return std::unexpected(sunna::error::backpressure);};
    madi::EXPECT!(!tx.pump(blocked));
    unsigned parts=0;
    auto send=[&](const T::packet& p) noexcept -> sunna::result<void> {
        auto received=rx.accept(p)??;
        ++parts;
        if(rx.accept(p) || received.size()!=(parts==257 ? src.size():0)) return std::unexpected(sunna::error::malformed);
        return {};
    };
    for(unsigned i=0;i<257;++i) madi::REQUIRE!(tx.pump(send)==(i==256));
    madi::EXPECT!(dst==src);
    madi::REQUIRE!(tx.start(4,std::span(src).first(7)) && rx.start(4,dst));
    madi::EXPECT!(!tx.pump([&](T::packet& p) noexcept -> sunna::result<void> {
        p.bytes[p.length-1]^=std::byte{1};
        rx.accept(p)??;
        return {};
    }));
}
struct factory {
    using input=unsigned;
    struct state { std::uint64_t stock{}; sunna::gameplay_rate rate{}; };
    static void advance(state& s,const std::array<unsigned,2>& cmd,std::uint64_t t) noexcept {
        if(t%113==0) s.rate.paused=3;
        if(*s.rate.step(2,3)) for(auto amount:cmd) s.stock=s.stock*37+amount;
    }
    static std::uint64_t digest(const state& s) noexcept {
        return s.stock^(std::uint64_t(s.rate.phase)<<48)^(std::uint64_t(s.rate.paused)<<56);
    }
};
using session=sunna::lockstep_session<factory,2,8,2>;
using view=sunna::predicted_turns<session,4>;
[[=madi::Suite{"modes","factory turns stall, recover and replay equal windows under asymmetric input"}]]
void factory_turns() {
    session host({}),peer({});
    view left({}),right({});
    for(unsigned base=1;base<=10000;base+=4) {
        for(unsigned i=0;i<4;++i) {
            unsigned t=base+i;
            madi::REQUIRE!(left.predict({t,0}).has_value() && right.predict({0,t+1}).has_value());
            madi::REQUIRE!(*host.submit(1,base+3-i,base+4-i));
        }
        madi::EXPECT!(!left.predict({}) && !right.predict({}) && !host.confirm(base+2));
        for(unsigned t=base;t<base+4;++t) {
            madi::REQUIRE!(*host.submit(0,t,t));
            madi::EXPECT!(!*host.submit(0,t,t) && !host.submit(0,t,0) && !host.confirm(t+1));
            auto c=host.confirm(t+2);
            madi::REQUIRE!(c.has_value());
            madi::REQUIRE!(peer.follow(*c).has_value());
            madi::EXPECT!(!peer.follow(*c));
            madi::REQUIRE!(*left.reconcile(*c)==base+4-t && *right.reconcile(*c)==base+4-t);
            madi::EXPECT!(factory::digest(peer.current())==factory::digest(host.current()));
            madi::EXPECT!(factory::digest(left.current())==factory::digest(right.current()) || t!=base+3);
        }
        madi::EXPECT!(factory::digest(left.current())==factory::digest(host.current()));
    }
    session::confirmation corrupt{10001,{},0};
    auto next=peer.current();
    factory::advance(next,{},10001);
    corrupt.digest=~factory::digest(next);
    madi::EXPECT!(!peer.follow(corrupt) && peer.halted() && peer.turn()==10000);
    madi::EXPECT!(!peer.recover(10001,next,corrupt.digest));
    madi::EXPECT!(peer.recover(10001,next,factory::digest(next)).has_value() && !peer.halted());
}
struct track {
    using input=int;
    struct cart { int x,v,rest,contact; };
    struct state { cart cars[2]{{64,0,0,0},{192,0,0,0}}; };
    static_assert(sizeof(state)==32);
    static void advance(state& s,const std::array<int,2>& drive,std::uint64_t) noexcept {
        for(unsigned i=0;i<2;++i) {
            auto& c=s.cars[i];
            if(!drive[i] && c.rest==8) continue;
            c.v=std::clamp(c.v+std::clamp(drive[i],-4,4),-8,8);
            if(!drive[i]) c.v-=int(c.v>0)-int(c.v<0);
            c.x+=c.v;
            c.contact=0;
            if(c.x<0 || c.x>256) {
                c.x=std::clamp(c.x,0,256);
                c.v=-c.v/2;
                c.contact=1;
            }
            c.rest=c.v ? 0 : std::min(8,c.rest+1);
        }
        auto& a=s.cars[0];
        auto& b=s.cars[1];
        if(a.x+8>b.x) {
            a.x=std::clamp((a.x+b.x-8)/2,0,248);
            b.x=a.x+8;
            std::swap(a.v,b.v);
            a.rest=b.rest=0;
            a.contact=b.contact=2;
        }
    }
    static auto hash(const state& s) noexcept { return sunna::state_hash128(std::as_bytes(std::span{&s,1})); }
    static auto digest(const state& s) noexcept { return hash(s).lo; }
};
[[=madi::Suite{"modes","track contacts and sleeping replay through lost and reordered confirmations"}]]
void track_replay() {
    using authority=sunna::lockstep_session<track,2,8>;
    using packet=authority::confirmation;
    static_assert(sizeof(packet)==24 && std::is_trivially_copyable_v<packet>);
    sunna::memory_bus bus({.seed=42,.link={.loss_ppm=100000,.latency=sunna::usec{2000},
        .jitter=sunna::usec{1000},.reorder_ppm=50000,.duplicate_ppm=30000}});
    auto sender=*bus.attach(),receiver=*bus.attach();
    authority server({});
    track::state reference{};
    sunna::predicted_turns<authority,4> view({});
    unsigned stalls=0,contacts=0,sleeps=0,corrections=0;
    auto run=[&]() noexcept {
        for(unsigned base=1;base<=10000;base+=4) {
            std::array<packet,4> sent{},received{};
            std::array<bool,4> ready{};
            std::array<track::state,4> confirmed_states{};
            for(unsigned i=0;i<4;++i) {
                unsigned t=base+i;
                int drive=t%100<30 ? 4 : t%100<60 ? -4 : 0;
                if(!view.predict({drive,0}) || !server.submit(0,t,drive) || !server.submit(1,t,-drive)) return false;
                auto confirmed=server.confirm(t);
                if(!confirmed) return false;
                sent[i]=*confirmed;
                track::advance(reference,{drive,-drive},t);
                if(track::hash(reference)!=track::hash(server.current())) return false;
                confirmed_states[i]=reference;
                contacts+=reference.cars[0].contact==2;
                sleeps+=reference.cars[0].rest==8;
            }
            // Bounded retransmission belongs to transport. Never advance past a missing turn.
            for(unsigned attempt=0;attempt<16;++attempt) {
                for(unsigned i=0;i<4;++i) if(!ready[i]) {
                    if(!sender.send(receiver.local_address(),std::as_bytes(std::span{&sent[i],1}),{})) return false;
                }
                while(auto due=bus.next_delivery()) {
                    bus.advance_to(*due);
                    receiver.receive([&](const sunna::datagram_view& d) noexcept {
                        if(d.bytes.size()!=sizeof(packet)) return;
                        packet p{};
                        if(!sunna::reader(d.bytes).read(p)) return;
                        if(p.turn<base || p.turn>=base+4) return;
                        received[p.turn-base]=p;
                        ready[p.turn-base]=true;
                    },64);
                }
                if(std::ranges::all_of(ready,std::identity{})) break;
                ++stalls;
            }
            for(unsigned i=0;i<4;++i) {
                if(!ready[i]) return false;
                auto depth=view.reconcile(received[i]);
                if(!depth) return false;
                corrections+=*depth>0;
                auto replay=confirmed_states[i];
                for(unsigned j=i+1;j<4;++j) track::advance(replay,{sent[j].commands[0],0},base+j);
                if(track::hash(replay)!=track::hash(view.current())) return false;
            }
            if(track::hash(view.current())!=track::hash(reference)) return false;
        }
        return true;
    };
    bool ok=false;
    auto counts=madi::bench::count([&]{ok=run();});
    madi::EXPECT!(ok && stalls && contacts && sleeps && corrections);
    madi::EXPECT!(counts && counts->allocations_tracked && counts->allocations==0);
}
[[=madi::Suite{"modes","bounded prefix codec requires exactly one complete record"}]]
void payloads() {
    sunna::turn_confirmation<std::array<unsigned,3>> odd{1,{1,2,3},7};
    static_assert(sizeof(odd)==32 && sunna::wire_type<decltype(odd)>);
    madi::EXPECT!(odd.valid());
    odd.reserved[0]=std::byte{1};
    madi::EXPECT!(!odd.valid());
    using payload=sunna::var_bytes<16>;
    std::array<std::byte,18> buffer{};
    payload p{};
    for(unsigned i=0;i<=16;++i) {
        p.length=i;
        if(i) p.bytes[i-1]=std::byte(i);
        madi::REQUIRE!(*p.encode(buffer)==i+2);
        auto wire=std::span(buffer).first(i+2);
        auto decoded=payload::decode(wire);
        madi::REQUIRE!(decoded && decoded->length==i && decoded->bytes==p.bytes);
        madi::EXPECT!(!payload::decode(wire.first(i+1)) && !p.encode(wire.first(i+1)));
    }
    buffer[0]=std::byte{17};
    madi::EXPECT!(!payload::decode(buffer));
}
}
