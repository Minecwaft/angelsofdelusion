export module sunna_tests.models;
import std;
import sunna;
import madi;
import sunna_fixture.movement;

export namespace sunna_tests::models {
using namespace movement;
struct unspecified {using input=intent;using state=world;static void step(world&,std::span<const intent>,tick) noexcept;};
static_assert(!sunna::game<unspecified>);
template<security S> bool deterministic() {
    metrics a,b,c,d;
    if(!exercise<owner,S>(2,2,a) || !exercise<owner,S>(2,2,b) ||
       !exercise<shared,S>(2,2,c) || !exercise<shared,S>(2,2,d)) return false;
    static_assert(budget_for<owner>({.max_players=2}).snapshot_bytes+2*sizeof(intent)==
                  budget_for<shared>({.max_players=2}).snapshot_bytes);
    return a.hash==b.hash && c.hash==d.hash && a.hash==c.hash &&
        a.payload<c.payload && a.bytes<c.bytes &&
        a.max_depth && a.replayed==b.replayed && a.mispredictions && c.mispredictions;
}
[[=madi::Suite{"models","shared and owner replay match over 10000 impaired ticks twice per transport"}]]
void repeat() {
    madi::EXPECT!(deterministic<security::none>());
    madi::EXPECT!(deterministic<security::aes128_gcm>());
}
[[=madi::Suite{"models","owner predictions are immediate and leave remote and private state unchanged"}]]
void local() {
    world w;
    intent action{2,1,9,1,0xa17c0001};
    owner::predict(w,action,1,1);
    madi::EXPECT!(w.visible[1].x==2 && !w.visible[0].x && !w.private_activations);
    madi::EXPECT!(!owner::continue_input(action).action);
    using H=host<bus_endpoint>;
    memory_bus bus;
    auto host=H::open(*bus.attach(),{.fingerprint=session_fingerprint<shared>()});
    madi::REQUIRE!(host.has_value());
    auto wrong=server_session<owner,H>::open(*host);
    madi::EXPECT!(!wrong && wrong.error()==sunna::error::protocol_mismatch);
}
template<security S> bool reports() {
    using H=host<bus_endpoint,S>;
    using protocol=rpc_binding<^^movement,authority,H>;
    memory_bus bus({.seed=105,.link=profile(1)});
    host_config options{.max_peers=2,.fingerprint=protocol::fingerprint};
    auto server=H::open(*bus.attach(),options);
    if(!server) return false;
    if constexpr(S==security::aes128_gcm) options.server_key=server->identity();
    options.accept_incoming=false;
    auto client=H::open(*bus.attach(),options);
    if(!client) return false;
    auto id=client->connect(server->endpoint().local_address(),bus.now());
    if(!id) return false;
    protocol tx(*server),rx(*client);
    authority a,view;
    if(!view.receiver.bind({0,1})) return false;
    bool ok=true;
    auto pump=[&](unsigned steps=200) {
        for(unsigned i=0;i<steps;++i) {
            auto service=[&](H& h,authority& state) {
                h.service(bus.now(),[&](const host_event& e) noexcept {
                    if(auto c=std::get_if<connected_event>(&e);c && c->incoming) state.owner=c->peer;
                    if(auto m=std::get_if<message_event>(&e))
                        ok &= protocol::dispatch(state,m->peer,m->channel,m->bytes).value_or(false);
                });
                (void)h.flush(bus.now());
            };
            service(*server,a);service(*client,view);
            bus.advance(usec{10000});
        }
    };
    pump();
    if(!client->connected(*id)) return false;
    auto publish=[&] {
        return a.public_state.publish({0,1},a.last,a.accepted,[&](const movement_update& u) noexcept {
            return tx.send_position(a.owner,u);
        })==true;
    };
    intent move{2,1,9,1,0};
    movement_report invalid{{1000,3,1,1,0,0},1};
    movement_report valid{advance({},move),1};
    if(!rx.send_report(*id,invalid) || !rx.send_report(*id,valid) || !rx.send_report(*id,valid)) return false;
    pump();
    if(a.accepted!=valid.proposed || a.refused!=2 || !publish()) return false;
    pump();
    order second{move,2};
    if(!rx.send_command(*id,second) || !rx.send_command(*id,second)) return false;
    pump();
    if(a.refused!=3 || a.accepted!=advance(valid.proposed,move) || !publish()) return false;
    pump();
    auto halfway=interpolate(view.history,0.5f);
    if(!ok || !view.valid || halfway.x!=3 || a.accepted.x!=4 || !view.history.recent() ||
       view.history.recent()->value!=a.accepted) return false;
    // Alternate only at drained boundaries. Independent ordered channels
    // do not guarantee ordering relative to each other.
    for(bool use_reports:{true,false}) {
        transform expected{};
        a.accepted={};
        auto base=a.last;
        for(unsigned j=1;j<=10000;++j) {
            auto request=sample(0,j);
            request.action=0;
            expected=advance(expected,request);
            if(use_reports) {
                if(!rx.send_report(*id,movement_report{expected,base+j})) return false;
            } else if(!rx.send_command(*id,order{request,base+j})) return false;
            for(unsigned i=0;i<500 && a.last!=base+j;++i) pump(1);
            if(a.last!=base+j || a.accepted!=expected || !publish()) return false;
        }
        pump();
        // Explicitly refresh the terminal projection after possible loss.
        for(unsigned i=0;i<8 && view.history.recent()->tick!=a.last;++i) {
            if(!publish()) return false;
            pump();
        }
        if(view.history.recent()->tick!=a.last || view.history.recent()->value!=expected) return false;
    }
    return ok && view.valid && a.refused==3;
}
[[=madi::Suite{"models","validate reports, deduplicate commands and interpolate accepted public updates"}]]
void validate() {
    for(unsigned repeat=0;repeat<2;++repeat) {
        madi::EXPECT!(reports<security::none>());
        madi::EXPECT!(reports<security::aes128_gcm>());
    }
}
}

export namespace sunna_tests::models {
// Capture the application payload before transport sealing. Changing only
// an owner's private action must leave the observer's bytes identical.
struct scripted {
    host_config cfg;
    unsigned action{},stage{},length{};
    std::array<std::byte,2048> bytes{};
    const auto& config() const noexcept {return cfg;}
    result<void> flush(usec) noexcept {return {};}
    result<void> disconnect(peer_id,unsigned) noexcept {return {};}
    result<void> send(peer_id id,std::uint8_t,proto::delivery,priority,std::span<const std::byte> wire) noexcept {
        if(id.slot==0 && stage==2) {
            if(wire.size()>bytes.size()) return std::unexpected(error::message_too_large);
            length=wire.size();std::memcpy(bytes.data(),wire.data(),length);
        }
        return {};
    }
    template<class Fn> void service(usec,Fn visit) noexcept {
        struct batch {unsigned newest,acked,count;std::array<intent,2> moves;};
        auto emit=[&](peer_id id,batch b) {
            visit(host_event{message_event{id,14,proto::delivery::sequenced,std::as_bytes(std::span{&b,1})}});
        };
        if(stage==0) {
            for(unsigned j=0;j<2;++j) visit(host_event{connected_event{{j,1},{},true}});
            batch b{2,0,2,{}};
            b.moves[0].action=action;
            b.moves[1].x=1;
            emit({1,1},b);
            b.moves[0].x=2;
            emit({1,1},b); // cannot replace the sealed tick
            b.moves[1].x=100;
            emit({0,1},b); // bad suffix must reject the entire message
            b.moves[1].x=-1;
            b.moves[0]={};
            emit({0,1},b); // slot 0 survives a reconnect in slot 1
        } else if(stage==2) {
            visit(host_event{disconnected_event{{1,1},disconnect_cause::remote,0}});
            visit(host_event{connected_event{{1,2},{},true}});
        }
        ++stage;
    }
};
template<class G> bool capture(unsigned action,scripted& io) {
    io.cfg.fingerprint=session_fingerprint<G>();io.action=action;
    auto server=server_session<G,scripted>::open(io,{.max_players=2,.tick_length=usec{10000}});
    if(!server) return false;
    for(unsigned t=0;t<4;++t) server->update(usec{t*10000},[](const auto&) noexcept {});
    auto first=server->inputs_at(1),second=server->inputs_at(2);
    return first && second && io.length && server->stats().malformed==1 &&
        !(*first)[0].x && !(*first)[1].x && (*second)[0].x==-1 && (*second)[1]==intent{} &&
        server->state().private_activations==unsigned(action!=0);
}
[[=madi::Suite{"models","private action bytes, whole-batch validation and reconnect slot isolation"}]]
void privacy() {
    scripted a,b,c,d;
    madi::REQUIRE!(capture<owner>(0,a) && capture<owner>(0xa17c0001,b));
    madi::REQUIRE!(capture<shared>(0,c) && capture<shared>(0xa17c0001,d));
    madi::EXPECT!(a.bytes==b.bytes && c.bytes!=d.bytes && c.length==a.length+2*sizeof(intent));
}
}

export namespace sunna_tests::models {
[[=madi::Suite{"models","initial lead cannot borrow a future submission and disconnect retires prediction"}]]
void lead() {
    using H=host<bus_endpoint>;
    memory_bus bus;
    host_config cfg{.max_peers=1,.fingerprint=session_fingerprint<owner>()};
    auto a=H::open(*bus.attach(),cfg),b=H::open(*bus.attach(),cfg);
    madi::REQUIRE!(a && b);
    auto id=b->connect(a->endpoint().local_address(),bus.now());
    madi::REQUIRE!(id.has_value());
    session_config options{.max_players=1,.tick_length=usec{10000},.input_lead=6,.prediction_diagnostics=true};
    auto server=server_session<owner,H>::open(*a,options);
    auto client=client_session<owner,H>::open(*b,*id,options);
    madi::REQUIRE!(server && client);
    client->submit({2,0,0,0,0xa17c0000});
    auto pump=[&] {
        auto ignore=[](const auto&) noexcept {};
        server->update(bus.now(),ignore);
        client->update(bus.now(),ignore);
        bus.advance(usec{1000});
    };
    for(unsigned i=0;i<100 && !client->ready();++i) pump();
    madi::REQUIRE!(client->ready() && client->current().visible[0].x==0);
    for(unsigned i=0;i<10;++i) pump();
    madi::EXPECT!(client->current().visible[0].x==2 && !server->state().visible[0].x);
    auto t=client->current_tick();
    madi::REQUIRE!(client->predicted_hash(t).has_value() && b->disconnect(*id).has_value());
    for(unsigned i=0;i<500;++i) pump();
    madi::EXPECT!(!client->ready() && !client->predicted_hash(t));
}
}
