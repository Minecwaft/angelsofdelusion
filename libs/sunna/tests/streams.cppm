export module sunna_tests.streams;
import std;
import sunna;
import madi;
import madi.bench;

namespace sunna_tests::farm {
using change=sunna::stream_policy<sunna::trigger::changed,sunna::delivery::ordered,sunna::retention::required,1,true>;
using motion=sunna::stream_policy<sunna::trigger::periodic,sunna::delivery::replaceable,sunna::retention::refreshed,3>;
struct [[=sunna::wire{}]] inventory { unsigned potatoes, harvested; };
using bag=sunna::state_update<inventory,change>;
using position=sunna::state_update<unsigned,motion>;
struct world {
    sunna::command_queue<unsigned,8> requests;
    sunna::request_cursor transactions;
    inventory current{};
    sunna::stream_receiver<inventory,change,1> receiver;
    sunna::stream_receiver<unsigned,motion,2> moves;
    unsigned locations[2]{};
    unsigned errors{}, deliveries{};
};
[[=sunna::rpc{.delivery=sunna::proto::delivery::reliable_ordered,.channel=1}]]
void harvest(world& w,sunna::peer_id peer,unsigned request) noexcept {
    if (!w.requests.push(peer,request)) ++w.errors;
}
[[=change::route(2)]] void items(world& w,const bag& m) noexcept {
    if(!w.receiver.accept(m,[&](const bag& b) noexcept -> sunna::result<void>{
        w.current=b.value; ++w.deliveries; return {};
    })) ++w.errors;
}
[[=motion::route(3)]] void move(world& w,const position& m) noexcept {
    if(!w.moves.accept(m,[&](const position& p) noexcept -> sunna::result<void>{
        w.locations[p.key.slot]=p.value;return {};
    })) ++w.errors;
}
}
export namespace sunna_tests::streams {
using namespace farm;
[[=madi::Suite{"streams","public batches retain the unsent suffix under pressure"}]]
void public_batches() {
    std::array<position,5> rows{};
    std::span<const position> pending{rows};
    unsigned sent=0;
    auto send=[&](std::span<const position> part) noexcept -> sunna::result<void> {
        if (part.data()!=rows.data()+sent || part.size()>2)
            return std::unexpected(sunna::error::invalid_argument);
        if (sent==2) return std::unexpected(sunna::error::capacity_exhausted);
        sent+=part.size();
        return {};
    };
    madi::EXPECT!(!sunna::send_public_batches(pending,send,sizeof(position)-1) && sent==0);
    madi::EXPECT!(!sunna::send_public_batches(pending,send,2*sizeof(position)));
    madi::EXPECT!(sent==2 && pending.size()==3 && pending.data()==rows.data()+2);
    auto retry=[&](std::span<const position> part) noexcept -> sunna::result<void> {
        if (part.data()!=rows.data()+sent || part.size()>2)
            return std::unexpected(sunna::error::invalid_argument);
        sent+=part.size();
        return {};
    };
    madi::EXPECT!(sunna::send_public_batches(pending,retry,2*sizeof(position)) && pending.empty() && sent==5);
}
[[=madi::Suite{"streams","freshness per entity and generation, wrap, retry and requests"}]]
void sequencing(){
    sunna::stream_history<unsigned,motion,2> history;
    for(unsigned i=1;i<=3;++i) madi::REQUIRE!(history.append({{0,1},i,i,i}).has_value());
    madi::EXPECT!(history.recent()->value==3 && history.recent(1)->value==2 && !history.recent(2));
    madi::EXPECT!(!history.append({{0,2},4,4,4}));
    history.clear();
    madi::EXPECT!(!history.recent());
    auto sample=[&](unsigned tick) {
        return history.interpolate(tick,[](unsigned a,unsigned b,unsigned n,unsigned d){return a+(b-a)*n/d;});
    };
    madi::EXPECT!(!sample(4));
    madi::REQUIRE!(history.append({{1,5},1,~0u-1,10}) && history.append({{1,5},2,2,18}));
    madi::EXPECT!(sample(0)==14 && sample(4)==18 && sample(~0u-3)==10);
    madi::EXPECT!(!history.append({{1,5},3,0,20}));
    world w;
    madi::REQUIRE!(w.moves.bind({0,1}) && w.moves.bind({1,1}));
    move(w,{{1,1},7,99,55});
    move(w,{{0,1},6,98,44});
    move(w,{{1,1},5,97,2});
    madi::EXPECT!(w.locations[0]==44 && w.locations[1]==55);
    w.moves.retire({0,1});
    madi::REQUIRE!(w.moves.bind({0,2}).has_value());
    move(w,{{0,2},~0u,99,4});
    move(w,{{0,2},0,100,5});
    move(w,{{0,1},11,101,999});
    madi::EXPECT!(w.locations[0]==5);
    sunna::stream_sender<unsigned,motion> s;
    auto send=[](const position&) noexcept -> sunna::result<void>{return {};};
    madi::EXPECT!(s.publish({0,2},1,4,send)==true);
    madi::EXPECT!(s.publish({0,2},2,5,send)==false);
    madi::EXPECT!(s.publish({0,2},4,6,send)==true);
    s.request();
    auto full=[](const position&) noexcept -> sunna::result<void>{ return std::unexpected(sunna::error::capacity_exhausted); };
    madi::EXPECT!(!s.publish({0,2},5,7,full));
    madi::EXPECT!(s.publish({0,2},5,7,send)==true);
}
struct [[=sunna::wire{}]] samples { std::array<float,2> values; };
[[=madi::Suite{"streams","signed zero is opt-in and NaN payloads remain exact"}]]
void signed_zero() {
    using normalized=sunna::stream_policy<sunna::trigger::changed,sunna::delivery::ordered,
        sunna::retention::required,1,true,sunna::zero_policy::equivalent>;
    sunna::stream_sender<samples,normalized> s;
    sunna::stream_sender<samples,change> exact;
    auto send=[](const auto&) noexcept -> sunna::result<void>{return {};};
    samples v{{0.f,std::bit_cast<float>(0x7fc00001u)}};
    madi::EXPECT!(s.publish({1,1},1,v,send)==true && exact.publish({1,1},1,v,send)==true);
    v.values[0]=std::bit_cast<float>(0x80000000u);
    madi::EXPECT!(s.publish({1,1},2,v,send)==false && exact.publish({1,1},2,v,send)==true);
    v.values[1]=std::bit_cast<float>(0x7fc00002u);
    auto full=[](const auto&) noexcept -> sunna::result<void>{return std::unexpected(sunna::error::backpressure);};
    madi::EXPECT!(!s.publish({1,1},3,v,full));
    madi::EXPECT!(s.publish({1,1},4,v,send)==true);
    madi::EXPECT!(s.publish({1,1},5,v,send,true)==true);
}
[[=madi::Suite{"streams","delivery failure preserves requests, marks and ordered queue heads"}]]
void backpressure(){
    using manual=sunna::stream_policy<sunna::trigger::requested,sunna::delivery::reliable,sunna::retention::required>;
    using dirty=sunna::stream_policy<sunna::trigger::changed,sunna::delivery::ordered,sunna::retention::required>;
    sunna::stream_sender<unsigned,manual> requested;
    sunna::stream_sender<unsigned,dirty> changed;
    bool full=true;
    unsigned sequence=0;
    auto send=[&](const auto& update) noexcept -> sunna::result<void>{
        if(full) return std::unexpected(sunna::error::capacity_exhausted);
        sequence=update.sequence;
        return {};
    };
    const sunna::stream_key key{0,1};
    madi::EXPECT!(requested.publish(key,1,9,send)==false);
    requested.request();
    madi::EXPECT!(!requested.publish(key,2,9,send));
    full=false;
    madi::EXPECT!(requested.publish(key,3,9,send)==true && sequence==1);
    madi::EXPECT!(requested.publish(key,4,10,send)==false);
    madi::EXPECT!(changed.publish(key,1,1,send)==true && sequence==1);
    madi::EXPECT!(changed.publish(key,2,2,send)==false);
    changed.mark();
    full=true;
    madi::EXPECT!(!changed.publish(key,2,2,send));
    full=false;
    madi::EXPECT!(changed.publish(key,3,2,send)==true && sequence==2);

    sunna::command_queue<unsigned,2> queue;
    madi::REQUIRE!(queue.push({},1) && queue.push({},2));
    madi::EXPECT!(!queue.push({},3));
    unsigned applied=0;
    auto apply=[&](unsigned tick,sunna::peer_id,unsigned value) noexcept -> sunna::result<void>{
        if(tick<9 && value==2) return std::unexpected(sunna::error::capacity_exhausted);
        applied=applied*10+value;
        return {};
    };
    madi::EXPECT!(!queue.drain(8,apply) && applied==1);
    madi::REQUIRE!(queue.push({},3).has_value());
    madi::EXPECT!(queue.drain(9,apply)==2u && applied==123);
}
[[=madi::Suite{"streams","host-confirmed inventory, durable retries, private recipients and mixed movement"}]]
void multiplayer(){
    using host=sunna::host<sunna::bus_endpoint>;
    using protocol=sunna::rpc_binding<^^farm,world,host>;
    sunna::memory_bus bus({.seed=42,.link={.loss_ppm=20'000,.latency=sunna::usec{2000},.duplicate_ppm=100000}});
    sunna::host_config cfg{.fingerprint=protocol::fingerprint};
    auto server=host::open(*bus.attach(),cfg);
    cfg.accept_incoming=false;
    auto client=host::open(*bus.attach(),cfg),observer=host::open(*bus.attach(),cfg);
    madi::REQUIRE!(server && client && observer);
    auto endpoint=server->endpoint().local_address();
    auto id=client->connect(endpoint,bus.now());
    madi::REQUIRE!(id.has_value());
    sunna::peer_id guest{};
    protocol tx(*server),rx(*client);
    world owner,other,authority;
    sunna::peer_set<2> nearby;
    for(auto w:{&owner,&other}){
        madi::REQUIRE!(w->receiver.bind({0,1}) && w->moves.bind({0,1}));
    }
    bool ok=true;
    auto pump=[&]{
        auto service=[&](host& h,world& w) {
            h.service(bus.now(),[&](const sunna::host_event& e) noexcept {
                if(auto m=std::get_if<sunna::message_event>(&e))
                    ok &= protocol::dispatch(w,m->peer,m->channel,m->bytes).value_or(false);
                if(auto c=std::get_if<sunna::connected_event>(&e);c && c->incoming)
                    ok &= nearby.add(c->peer).has_value();
                if(auto d=std::get_if<sunna::disconnected_event>(&e);d && &h==&*server)
                    nearby.remove(d->peer);
            });
            (void)h.flush(bus.now());
        };
        service(*server,authority); service(*client,owner); service(*observer,other);
        bus.advance(sunna::usec{10000});
    };
    for(unsigned t=0;t<200;++t) pump();
    madi::REQUIRE!(client->connected(*id) && nearby.peers().size()==1);
    sunna::stream_sender<inventory,change> inventory_stream;
    sunna::stream_sender<unsigned,motion> movement[2];
    sunna::peer_id recipient;
    unsigned sends=0;
    auto counts=madi::bench::count([&]{
        for(unsigned tick=1;tick<=10000;++tick){
            if(tick==3000) {
                // Join after the durable command. The first periodic movement
                // is a full public value. Only the owner sees the refresh.
                ok &= authority.current.harvested && !other.locations[0];
                auto joining=observer->connect(endpoint,bus.now());
                if(!joining) {ok=false;return;}
                guest=*joining;
            }
            if(tick==1 || tick==20) ok &= rx.send_harvest(*id,1).has_value();
            pump();
            auto applied=authority.requests.drain(tick,[&](unsigned,sunna::peer_id p,unsigned request) noexcept -> sunna::result<void>{
                recipient=p;
                auto result=authority.transactions.commit(request,[&]() noexcept -> sunna::result<void>{
                    ++authority.current.potatoes;
                    authority.current.harvested=1;
                    return {};
                });
                if(!result) return std::unexpected(result.error());
                return {};
            });
            ok &= applied.has_value();
            if(authority.current.harvested){
                if(tick==5000) inventory_stream.request();
                auto r=inventory_stream.publish({0,1},tick,authority.current,[&](const bag& b) noexcept {
                    return tx.send_items(recipient,b);
                });
                ok &= r.has_value(); sends+=r.value_or(false);
            }
            unsigned i=0;
            for(auto peer:nearby.peers()){
                auto r=movement[i++].publish({0,1},tick,tick,[&](const position& p) noexcept {return tx.send_move(peer,p);});
                ok &= r.has_value();
            }
        }
    });
    madi::EXPECT!(ok && counts && counts->allocations_tracked && counts->allocations==0);
    madi::REQUIRE!(observer->connected(guest) && nearby.peers().size()==2);
    madi::EXPECT!(owner.current.potatoes==1 && owner.deliveries==2 && sends==2 && other.deliveries==0);
    madi::EXPECT!(owner.locations[0]>9900 && other.locations[0]>9900 && !other.errors && !authority.errors && !owner.errors);

    // Rejoin after a harvest. The fixture explicitly assigns the returning
    // player to the same inventory. A retry must not grant the item again.
    auto stale=recipient;
    madi::REQUIRE!(client->disconnect(*id).has_value());
    for(unsigned t=0;t<700;++t) pump();
    madi::REQUIRE!(nearby.peers().size()==1 && !server->connected(stale));
    auto fresh=client->connect(endpoint,bus.now());
    madi::REQUIRE!(fresh.has_value());
    for(unsigned t=0;t<200;++t) pump();
    madi::REQUIRE!(client->connected(*fresh) && nearby.peers().size()==2);
    madi::REQUIRE!(rx.send_harvest(*fresh,1).has_value());
    for(unsigned t=0;t<200;++t) pump();
    auto retried=authority.requests.drain(10001,[&](unsigned,sunna::peer_id peer,unsigned request) noexcept -> sunna::result<void>{
        recipient=peer;
        auto result=authority.transactions.commit(request,[&]() noexcept -> sunna::result<void>{
            ++authority.current.potatoes;
            return {};
        });
        if(!result) return std::unexpected(result.error());
        return {};
    });
    madi::REQUIRE!(retried==1u && recipient!=stale && authority.current.potatoes==1);
    owner.current={};
    inventory_stream.request();
    madi::REQUIRE!(inventory_stream.publish({0,1},10002,authority.current,[&](const bag& b) noexcept {
        return tx.send_items(recipient,b);
    })==true);
    for(unsigned t=0;t<200;++t) pump();
    madi::EXPECT!(ok && owner.current.potatoes==1 && owner.deliveries==3 && !other.deliveries);
}
}
