export module nangong_tests.input;
import std;
import nangong;
import hoshino;
import madi;
import madi.bench;
import sunna;
import nangong_fixture;

export namespace nangong_tests {
using namespace nangong;
[[=madi::Suite{"input","durable settings skip unknown fields and reject duplicates and type changes"}]]
void durable() {
    struct First { unsigned old,kept; };
    struct Patch { unsigned kept,added=47; };
    struct Wrong { int kept; };
    using Next=hoshino::settings<Patch,7>;
    auto data=hoshino::settings<First,7>::save({1,2});
    auto loaded=Next::load(data);
    madi::REQUIRE!(loaded && loaded->kept==2 && loaded->added==47);
    using Invalid=hoshino::settings<Wrong,7>;
    madi::EXPECT!(!Invalid::load(data));
    madi::EXPECT!(!Next::load(std::span(data).first(data.size()-1)));
    std::memcpy(data.data()+28,data.data()+12,4);
    madi::EXPECT!(!Next::load(data));
}
[[=madi::Suite{"capture","startup failure releases the input registration guard"}]]
void capture_reservation() {
    if (!madi::bench::allocations_tracked()) { madi::EXPECT!(false); return; }
    struct discard { void receive(const nangong::report &) noexcept {} } events;
    auto c=std::make_unique<nangong::capture>();
    for(unsigned i=0;i<2;++i) {
        auto attempt=[&] {
            madi::bench::fail_nothrow fail(1);
            return c->start(nangong::sink::bind(events));
        }();
        madi::EXPECT!(!attempt && attempt.error()==std::errc::not_enough_memory);
    }
}
[[=madi::Suite{"capture","map startup allocation failures unwind before retry"}]]
void map_reservations() {
    using Map = hoshino::bounded_map<unsigned,unsigned>;
    for (unsigned n : {1u,2u}) {
        auto r = [n] {
            madi::bench::fail_nothrow fail(n);
            return Map::open(32);
        }();
        if (n == 1) {
            madi::EXPECT!(!r && r.error()==std::errc::not_enough_memory);
        } else {
            madi::EXPECT!(r && r->insert(1,2));
        }
        auto retry = Map::open(32);
        madi::EXPECT!(retry && retry->insert(1,2));
    }
}
[[=madi::Suite{"capture","full-rate reports survive independent consumers and presentation rebasing"}]]
void motion() {
    auto q=std::make_unique<input<16384,2>>(0);
    q->ui.enable(true);
    bool ok=true;
    auto audit=madi::bench::count([&] {
        for(unsigned i=1;i<=16384;++i) q->ingest({i,1,input_kind::mouse,0,1,-2});
        auto at=q->latest({0,1});
        ok &= at && at->x==16384 && at->y==-32768;
        unsigned seen=0;
        auto consume=[&](observation r) noexcept -> result<void> {
            ok &= r.sequence==++seen;return {};
        };
        ok &= q->gameplay.through(16384,consume).has_value() && seen==16384;
        q->ingest({16385,1,input_kind::mouse,0,5,3});
        auto fresh=q->latest({0,1});
        ok &= fresh && at && fresh->since(*at)->x==5 && fresh->since(*fresh)->x==0;
        ok &= !q->ui.through(16385,consume) && q->ui.stats().dropped==1;
        q->ui.reset();
        q->ingest({16386,1,input_kind::removal});
        q->ingest({16387,2,input_kind::mouse,0,4,6});
        ok &= !q->latest({0,1}) && q->latest({0,2})->x==4;
    });
    madi::EXPECT!(ok && audit && audit->allocations_tracked && !audit->allocations);
}
[[=madi::Suite{"capture","synthetic reporting rates and render schedules preserve every tick total"}]]
void rates() {
    events<16384> q;
    for(unsigned hz:{125,250,500,1000,2000,4000,8000})
    for(unsigned rate:{30,60,120,240})
    for(unsigned render:{0,30,60,120,144,240,360,500}) {
        q.reset();
        unsigned sent=0,tick=0,total=0;
        for(unsigned now=0;now<240000;) {
            now=std::min(240000u,now+(render?240000/render:(now%2?31451u:1223u)));
            while(sent<hz && (sent+1)*240000/hz<=now) {
                ++sent;
                madi::REQUIRE!(q.push({.time=sent*240000/hz,.x=1}));
            }
            while(tick<rate && (tick+1)*240000/rate<=now) {
                ++tick;
                auto n=q.through(tick*240000/rate,[&](observation r) noexcept -> result<void> {total+=r.x;return {};});
                madi::REQUIRE!(n && total==tick*hz/rate);
            }
        }
        madi::EXPECT!(total==hz);
    }
}
enum class command { move,select };
[[=madi::Suite{"input","device travel, settings, contexts and window events are headless"}]]
void routing() {
    state s;
    router r;
    bindings<command> b;
    madi::REQUIRE!(b.assign(0,{0,1}).has_value());
    madi::REQUIRE!(b.bind(command::move,{.code=3,.type=signal::axis,.threshold=400}).has_value());
    auto bytes=b.save(0);
    madi::REQUIRE!(bytes.has_value());
    bindings<command> other;
    madi::EXPECT!(other.restore(command::move,*bytes).has_value());
    (*bytes)[0]^=std::byte{1};
    madi::EXPECT!(!other.restore(command::move,*bytes));
    madi::EXPECT!(b.name(command::move)=="move");
    for(int x:{0,410,390,450,0}) {
        madi::EXPECT!(s.apply({.device={0,1},.type=input_kind::axis,.code=3,.x=x}));
        b.update(s,r,0,0);
        madi::EXPECT!(b.read(command::move).held==(x>=400));
    }
    madi::EXPECT!(b.bind(command::select,{.code=30}).has_value());
    s.apply({.device={0,1},.type=input_kind::key,.code=30,.x=1});
    b.update(s,r,0,0);
    madi::EXPECT!(b.read(command::select).pressed);
    b.release(r.route(true,1));
    madi::EXPECT!(b.read(command::select,true).released);
    r.route(true,0);
    b.update(s,r,0,0);
    madi::EXPECT!(!b.read(command::select).held);
    s.apply({.device={0,1},.type=input_kind::removal});
    madi::EXPECT!(!s.apply({.device={0,1},.type=input_kind::key,.code=30,.x=1}));
    window_state w;
    w.apply({.type=input_kind::resize,.x=1920,.y=1080});
    w.apply({.type=input_kind::dpi,.x=144});
    w.apply({.type=input_kind::focus,.x=1});
    w.apply({.type=input_kind::display});
    madi::EXPECT!(w.focused && w.display_changed && w.logical(w.width)==1280);
}
[[=madi::Suite{"input","aim at action survives later movement and malformed actions fail validation"}]]
void actions() {
    precision<2> p;
    madi::REQUIRE!(p.open(0,1000).has_value());
    madi::EXPECT!(p.edge(125,1,true,42,9).has_value());
    madi::EXPECT!(p.edge(125,1,false,43,9).has_value());
    madi::EXPECT!(!p.edge(200,1,true,43,9));
    auto v=p.seal(99,10);
    madi::EXPECT!(v.valid() && !v.held && v.count==2 && v.actions[0].x==42 && v.x==99);
    auto duplicate=v;
    duplicate.actions[1].control=duplicate.actions[0].control;
    duplicate.held=2;
    madi::EXPECT!(!duplicate.valid());
    v.actions[1].ordinal=0;
    madi::EXPECT!(!v.valid());
}
}

export namespace nangong_tests {
[[=madi::Suite{"network","10000 ticks twice under loss and correction preserve action identity"}]]
void network() {
    using namespace nangong_fixture;
    metrics a,b;
    madi::REQUIRE!(run<sunna::security::none>(2,2,a));
    madi::REQUIRE!(run<sunna::security::none>(2,2,b));
    madi::EXPECT!(a.final==b.final && a.replays==b.replays && a.missing<20 && a.missing==b.missing);
}
}
export namespace nangong_tests {
[[=madi::Suite{"input","IME and clipboard-independent text respect boundaries and focus"}]]
void text() {
    text_input<4> t;
    madi::EXPECT!(t.apply({.type=input_kind::composition,.x=0,.y=2}).has_value());
    madi::EXPECT!(t.apply({.type=input_kind::composition,.x=1,.y=0xd83d}).has_value());
    madi::EXPECT!(t.apply({.type=input_kind::composition,.x=2,.y=0xde00}).has_value());
    madi::EXPECT!(t.apply({.type=input_kind::text,.x=0x1f600}).has_value());
    madi::EXPECT!(t.text()==t.composition() && t.text().size()==4);
    madi::EXPECT!(!t.apply({.type=input_kind::text,.x=65}));
    madi::EXPECT!(t.apply({.type=input_kind::focus}).has_value() && t.composition().empty());
}
[[=madi::Suite{"input","sealed deadlines advance the producer floor"}]]
void deadlines() {
    sampling_clock clock{10000003};
    auto deadline=clock.deadline(std::chrono::microseconds{33333});
    madi::REQUIRE!(deadline && *deadline==333330);
    events<4> q;
    auto accept=[](observation) noexcept -> result<void>{return {};};
    madi::REQUIRE!(q.seal(*deadline,accept).has_value());
    madi::REQUIRE!(q.push({.time=*deadline}));
    std::uint64_t seen{};
    auto next=q.seal(*deadline+1,[&](observation e) noexcept -> result<void> {seen=e.time; return {};});
    madi::EXPECT!(next && *next==1 && seen==*deadline+1);
    madi::EXPECT!(q.seal(*deadline+100,accept)==0);
    q.reset();
    madi::EXPECT!(q.seal(*deadline+100,accept).has_value());
}
[[=madi::Suite{"network","local catch-up samples once per tick and clears impulses"}]]
void local() {
    using namespace nangong_fixture;
    using H=sunna::host<sunna::bus_endpoint>;
    sunna::memory_bus bus;
    auto host=H::open(*bus.attach(),{.fingerprint=sunna::session_fingerprint<game>()});
    madi::REQUIRE!(host.has_value());
    auto server=sunna::server_session<game,H>::open(*host,{.max_players=1,.tick_length=sunna::usec{10000}});
    madi::REQUIRE!(server.has_value());
    auto player=server->attach_local_player();
    madi::REQUIRE!(player.has_value());
    auto ignore=[](const auto&) noexcept {};
    server->update(bus.now(),ignore);
    unsigned calls=0;
    bool valid=true;
    auto n=server->update_with_inputs(sunna::usec{40000},ignore,[&](unsigned i,unsigned t,sunna::usec until) noexcept {
        valid &= i==0 && t==++calls && until.count()==10000*t;
        return sample(t);
    });
    madi::EXPECT!(valid && n==4 && calls==4);
    player->submit(sample(6));
    server->update(sunna::usec{60000},ignore);
    auto a=server->inputs_at(5),b=server->inputs_at(6);
    madi::EXPECT!(a && b && (*a)[0]==sample(6) && (*b)[0]==game::continue_input(sample(6)));
}
}
export namespace nangong_tests {
[[=madi::Suite{"capture","a click keeps its aim while presentation moves ahead without double application"}]]
void pointer() {
    devices<2> d;
    auto created=d.ingest({0,99,input_kind::arrival});
    madi::REQUIRE!(created.has_value());
    auto base=d.views[0].latest();
    madi::REQUIRE!(base.has_value());
    pointer_tick<2> tick;
    tick.rebase(*base);
    std::array records{*d.ingest({125,99,input_kind::mouse,1,20,5}),
                       *d.ingest({250,99,input_kind::mouse,2,-8,3})};
    auto aim=[](checkpoint p) noexcept {return std::pair{int(p.x),int(p.y)};};
    auto map=[](unsigned button) noexcept {return std::optional<unsigned>{button};};
    auto sample=tick.collect(records,0,300,aim,map);
    madi::REQUIRE!(sample && std::get<0>(sample->packet).count==2);
    madi::EXPECT!(std::get<0>(sample->packet).actions[0].x==20 && std::get<0>(sample->packet).x==12);
    auto extra=d.ingest({375,99,input_kind::mouse,0,14,2});
    auto view=d.views[0].latest();
    madi::REQUIRE!(extra && view);
    auto delta=view->since(sample->incorporated);
    madi::EXPECT!(delta && delta->x==14 && delta->y==2);
    auto next=tick.collect(std::span{&*extra,1},300,400,aim,map);
    madi::EXPECT!(next && std::get<0>(next->packet).x==26 && view->since(next->incorporated)->x==0);
}
}

export namespace nangong_tests {
[[=madi::Suite{"capture","device preferences require unique evidence and explicit generation assignment"}]]
void identity() {
    descriptor a{.token=8,.vendor=2},b=a;
    b.token=9;
    auto p=preference::remember(1,0,a);
    madi::EXPECT!(!p.reconnect(std::array{a,b}));
    a.serial[0]='a';b.serial[0]='b';
    auto saved=preference_settings::save(preference::remember(1,0,a));
    auto pref=preference_settings::load(saved);
    a.token=12;
    madi::REQUIRE!(pref && pref->reconnect(std::array{b,a})==12);
    b.serial=a.serial;
    madi::EXPECT!(!pref->reconnect(std::array{a,b}));
    bindings<command> one,two;
    madi::REQUIRE!(one.bind(command::move,{}).has_value() && one.bind(command::move,{.device=1}).has_value());
    madi::REQUIRE!(one.assign(0,{4,1}).has_value() && one.assign(1,{2,1}).has_value());
    state s;
    s.apply({.device={4,1},.type=input_kind::key,.x=1});
    one.update(s,{},0,0);
    madi::EXPECT!(one.read(command::move).held);
    s.apply({.device={4,2},.type=input_kind::key,.x=1});
    one.update(s,{},0,0);
    madi::EXPECT!(one.read(command::move,true).released);
    madi::REQUIRE!(two.bind(command::select,{.player=1}).has_value() && two.assign(0,s.id).has_value());
    two.update(s,{},1,0);
    madi::EXPECT!(two.read(command::select).held);
    two.detach(s.id);
    madi::EXPECT!(!two.read(command::select).held);
}
[[=madi::Suite{"input","minimize and focus unwind capture, composition and failed display placement"}]]
void lifecycle() {
    window_state w;
    text_input<> t;
    cursor_state c;
    for(int dpi:{96,144,192,96}) {
        w.apply({.type=input_kind::focus,.x=1});
        w.apply({.type=input_kind::resize,.x=800,.y=600});
        w.apply({.type=input_kind::dpi,.x=dpi});
        c.request(w.active(),false,true,true);
        madi::EXPECT!(c.hidden && c.dragging && c.confined && w.logical(dpi)==96);
        madi::REQUIRE!(t.apply({.type=input_kind::composition,.y=1}).has_value());
        madi::REQUIRE!(t.apply({.type=input_kind::composition,.x=1,.y='a'}).has_value());
        source minimize{.type=input_kind::resize};
        w.apply(minimize);
        c.request(w.active(),false,true,true);
        madi::EXPECT!(t.apply(minimize).has_value() && t.composition().empty());
        madi::EXPECT!(!c.dragging && !c.confined && !c.hidden);
        w.apply({.type=input_kind::focus});
    }
    unsigned restored=0;
    auto placed=place_window([]() noexcept -> hoshino::result<void> {
        return std::unexpected(std::make_error_code(std::errc::invalid_argument));
    },[&]() noexcept -> hoshino::result<void> {++restored;return {};});
    madi::EXPECT!(!placed && restored==1);
}

[[=madi::Suite{"input","a modal move loop relays timer ticks to the step only while it runs"}]]
void modal_loop() {
    static_assert(requires(nangong::window& w) { w.pump([]() noexcept {}); });
    static_assert(requires(nangong::window& w,void(&f)() noexcept) { w.pump(f); }); // a plain function
    using relay=nangong::modal_relay;
    unsigned steps=0;
    relay idle{};
    madi::EXPECT!(!idle.enter() && !idle.tick(relay::timer_id)); // no step: plain pump()
    relay r{&steps,+[](void* p) noexcept {++*static_cast<unsigned*>(p);}};
    madi::EXPECT!(!r.tick(relay::timer_id));                  // not in a modal loop yet
    madi::REQUIRE!(r.enter());
    madi::EXPECT!(!r.enter());                                // a nested enter keeps one timer
    madi::EXPECT!(r.tick(relay::timer_id) && r.tick(relay::timer_id) && steps==2);
    madi::EXPECT!(!r.tick(relay::timer_id+1) && steps==2);    // someone else's timer
    madi::EXPECT!(r.exit() && !r.exit());
    madi::EXPECT!(!r.tick(relay::timer_id) && steps==2);
}
}

export namespace nangong_tests {
[[=madi::Suite{"capture","focus loss releases held keys, buttons, hats and mouse buttons once"}]]
void blur() {
    // A real session origin: synthetic releases must subtract it exactly once.
    constexpr std::uint64_t origin=1'000'000;
    auto q=std::make_unique<input<64,4>>(origin);
    q->ingest({origin+1,7,input_kind::key,30,1});
    q->ingest({origin+2,7,input_kind::key,31,1});
    q->ingest({origin+3,7,input_kind::key,31,0});
    q->ingest({origin+4,8,input_kind::button,3,1});
    q->ingest({origin+5,8,input_kind::hat,2,0,0,0,7});
    q->ingest({origin+6,8,input_kind::axis,4,-20000});
    q->ingest({origin+7,9,input_kind::mouse,1|4});
    std::array<state,4> held{};
    std::array<observation,16> log{};
    unsigned n=0;
    auto collect=[&](observation e) noexcept -> result<void> {
        held[e.device.slot].apply(e);
        if(n<log.size()) log[n]=e;
        ++n;
        return {};
    };
    madi::REQUIRE!(q->gameplay.through(7,collect).has_value() && n==7);
    bindings<command> b;
    madi::REQUIRE!(b.assign(0,held[1].id).has_value());
    madi::REQUIRE!(b.bind(command::select,{.code=2,.type=signal::hat}).has_value());
    b.update(held[1],{},0,0);
    madi::REQUIRE!(b.read(command::select).held && held[1].axes[2]==0);
    q->ingest({origin+200,0,input_kind::focus});
    madi::REQUIRE!(q->gameplay.through(200,collect).has_value() && n==11);
    madi::EXPECT!(q->gameplay.stats().late==0 && log[7].time==200 && log[10].time==200);
    madi::EXPECT!(held[0].keys.none() && held[1].buttons.none() && held[2].mouse==0);
    madi::EXPECT!(log[7].type==input_kind::key && log[7].code==30 && log[7].x==0);
    madi::EXPECT!(log[8].type==input_kind::button && log[8].code==3 && log[8].x==0);
    madi::EXPECT!(log[9].type==input_kind::hat && log[9].code==2 && held[1].axes[2]==-1);
    madi::EXPECT!(log[10].type==input_kind::mouse && log[10].code==(2u|8u) && log[10].sequence==11);
    madi::EXPECT!(held[1].axes[4]==-20000 && held[1].observed[4]);
    b.update(held[1],{},0,0);
    madi::EXPECT!(b.read(command::select,true).released);
    q->ingest({origin+300,0,input_kind::focus});
    madi::EXPECT!(q->gameplay.through(300,collect).has_value() && n==11);
}
[[=madi::Suite{"capture","disabled consumers, jitter, delayed batches and equal timestamps"}]]
void batches() {
    input<4,1> q(100);
    q.ui.enable(false);
    unsigned count=0;
    auto visit=[&](observation e) noexcept -> result<void> {
        if(e.sequence!=++count || e.time<e.source_time) return std::unexpected(error::unordered);
        return {};
    };
    for(unsigned i=0;i<1000;++i) {
        for(unsigned j=0;j<4;++j) q.ingest({.time=120+i*10,.device=1,.x=1,.source_time=110+i*10+j/2},123+i*10);
        madi::REQUIRE!(q.gameplay.seal(20+i*10,visit)==4);
    }
    auto stats=q.ui.stats();
    madi::EXPECT!(!stats.enabled && !stats.dropped && !stats.pending && count==4000);
    q.ui.enable(true);
    q.ingest({.time=11000,.device=1,.x=3,.source_time=10000},11005);
    madi::EXPECT!(q.ui.stats(10900).oldest_age==0 && q.ui.stats().pending==1);
    madi::EXPECT!(q.gameplay.seal(12000,visit)==1 && q.gameplay.stats().late==0);
    madi::EXPECT!(q.latest({0,1})->x==4003 && q.gameplay.stats().max_publication_delay==5);
    q.ingest({11001,1,input_kind::removal});
    madi::EXPECT!(!q.latest({0,1}) && q.stale_reads()==1);
}
}

export namespace nangong_tests {
[[=madi::Suite{"input","independent calibrated travel, suppression, discovery and binding conflicts"}]]
void calibrated() {
    calibration axis{-500,100,400,1};
    madi::EXPECT!(axis(-1000)==32767 && !axis(100) && axis(400)==-32767);
    calibration trigger{0,0,255};
    madi::EXPECT!(trigger(255)==32767 && trigger(-1)==0);
    madi::EXPECT!(hat(8)==vector2{} && hat(3,1,4).y==-1 && pedals(-43).y==43);
    madi::EXPECT!(radial({3,4},5)==vector2{} && radial({900,0},20,500)->x==32767 && !radial({},5,4));
    state s;
    bindings<command> b;
    madi::REQUIRE!(b.assign(1,{2,3}).has_value());
    observation o{.device={2,3},.type=input_kind::axis,.code=27,.x=5000};
    madi::EXPECT!(!b.discover(o,2,7));
    s.apply({.device=o.device,.type=o.type,.code=o.code,.x=0});
    auto found=b.discover(o,2,7,&s);
    madi::REQUIRE!(found && found->device==1 && found->type==signal::axis);
    found->threshold=20000;found->release_threshold=12000;
    found->calibrated=1;found->range=trigger;
    madi::REQUIRE!(b.bind(command::move,*found).has_value());
    madi::EXPECT!(b.conflict(*found)==0 && !b.bind(command::select,*found));
    bool actuated=false;
    for(auto x:{128,160,128,80}) {
        o.x=x;s.apply(o);b.update(s,{},2,7);
        bool active=b.read(command::move).held;
        madi::EXPECT!(active==(x==160 || (x==128 && actuated)));
        if(x==160) actuated=true;
    }
    madi::EXPECT!(!b.bind(command::move,{.player=2,.context=7,.code=30}));
    found->shared=1;
    madi::REQUIRE!(b.rebind(0,command::move,*found).has_value() && b.bind(command::select,*found).has_value());
    found->code=512;
    madi::EXPECT!(!b.rebind(0,command::move,*found));
    auto bytes=b.save(0);
    madi::REQUIRE!(bytes.has_value());
    (*bytes)[0]=std::byte{2};
    madi::EXPECT!(!b.restore(command::move,*bytes));
}
[[=madi::Suite{"input","ordered chords, repeated presses and direction policies replay from packets"}]]
void history() {
    precision<4> frame;
    madi::REQUIRE!(frame.open(0,100).has_value());
    for(auto c:{transition{0,true},transition{0,false},transition{0,true},transition{1,true}})
        madi::REQUIRE!(frame.edge(50,c.control,c.down,0,0).has_value());
    auto packet=frame.seal(0,0);
    action_history<4> h;
    madi::REQUIRE!(h.append(0,packet).has_value());
    auto a=h.sequence[0],b=h.sequence[1];
    madi::EXPECT!(h.chord(3,0) && direction(opposing::first,a,b)==-1 && direction(opposing::last,a,b)==1);
    madi::EXPECT!(!direction(opposing::neutral,a,b) && direction(opposing::negative,a,b)==-1);
    std::array sequence{transition{0,true},transition{0,false},transition{0,true},transition{1,true}};
    madi::EXPECT!(h.ends_with(sequence,32767,0) && !h.ends_with(sequence,32768,0));
    std::swap(sequence[2],sequence[3]);
    madi::EXPECT!(!h.ends_with(sequence,32767,0) && !h.append(0,packet) && h.total==4);
}
}

export namespace nangong_tests {
[[=madi::Suite{"input","focus rebases motion and releases held buttons until neutral"}]]
void regain() {
    struct packet {unsigned held{},pressed{},released{};std::array<unsigned,4> axes{};};
    timeline<16> q(100,10);
    for(auto e:{event{1,0,1,1,{5000}},event{11,0,0,0,{},change::blur},
                event{21,0,0,0,{},change::focus},event{22,0,1,1,{5000}},event{31,0,1},event{32,0,1,1}})
        madi::REQUIRE!(q.push(e).has_value());
    madi::EXPECT!(q.next<packet>(10)->pressed==1 && q.next<packet>(20)->released==1);
    auto still=q.next<packet>(30);
    madi::EXPECT!(still && !still->pressed && !still->held && still->axes[0]==128 && q.next<packet>(40)->pressed==1);
    pointer_tick<1> t;
    t.suspend();
    auto aim=[](checkpoint p) noexcept {return std::pair{int(p.x),int(p.y)};};
    auto map=[](unsigned i) noexcept {return std::optional<unsigned>{i};};
    madi::EXPECT!(!t.collect({},0,5,aim,map));
    t.resume({{1,3},4,200,0},1);
    std::array batch{observation{6,5,{1,3},input_kind::mouse,1,2},
                     observation{6,6,{1,3},input_kind::mouse,2,4},
                     observation{7,7,{1,3},input_kind::mouse,1,5},
                     observation{8,8,{1,3},input_kind::removal}};
    madi::EXPECT!(!t.collect(batch,5,9,aim,map));
    auto p=t.collect(std::span{batch}.first(3),5,9,aim,map);
    madi::EXPECT!(p && std::get<0>(p->packet).count==1 && std::get<0>(p->packet).actions[0].x==211 && p->incorporated.sequence==7);
}
}

export namespace nangong_tests {
[[=madi::Suite{"capture","replacement storms invalidate old motion without coupling consumer stalls"}]]
void replacement() {
    input<8,1> q(0);
    q.ui.enable(false);
    bool valid=true;
    auto audit=madi::bench::count([&] {
        for(unsigned i=1;i<=10000;++i) {
            auto now=3*i;
            q.ingest({now,i%2,input_kind::mouse,0,int(i),0});
            auto current=q.latest({0,i});
            valid &= current && current->x==i;
            q.ingest({now+1,i%2,input_kind::removal});
            valid &= !q.latest({0,i});
            if(i%64==0) {
                valid &= q.gameplay.stats().discontinuous && q.gameplay.stats().pending==8;
                q.gameplay.reset();
            }
        }
    });
    madi::EXPECT!(audit && audit->allocations_tracked && !audit->allocations && valid);
    madi::EXPECT!(q.stale_reads()==10000 && !q.ui.stats().dropped && q.gameplay.stats().dropped);
    q.ui.enable(true);
    q.ingest({30002,4,input_kind::mouse,0,7,8});
    auto read=q.ui.through(30002,[](observation o) noexcept -> result<void> {
        if(o.device.generation!=10001 || o.x!=7) return std::unexpected(error::invalid_device);
        return {};
    });
    madi::EXPECT!(read==1 && q.gameplay.stats().discontinuous);
}
[[=madi::Suite{"input","incomplete composition and unobserved axes do not activate controls"}]]
void incomplete() {
    text_input<> edit;
    madi::REQUIRE!(edit.apply({.type=input_kind::composition,.y=2}).has_value());
    madi::REQUIRE!(edit.apply({.type=input_kind::composition,.x=1,.y=65}).has_value());
    madi::EXPECT!(edit.composition().empty());
    madi::REQUIRE!(edit.apply({.type=input_kind::composition,.x=-1}).has_value());
    madi::EXPECT!(!edit.apply({.type=input_kind::composition,.x=2,.y=66}));
    state s;
    s.apply({.device={1,1},.type=input_kind::arrival});
    axis_map map{0,1,axis_role::steering,{0,128,255}};
    auto image=axis_settings::save(map);
    auto saved=axis_settings::load(image);
    madi::REQUIRE!(saved && saved->valid() && !saved->read(s,s.id));
    s.apply({.device=s.id,.type=input_kind::axis,.code=1,.x=255});
    madi::EXPECT!(saved->read(s,s.id)==32767 && !saved->read(s,{1,2}));
}
}

export namespace nangong_tests {
[[=madi::Suite{"capture","merge uses capture order and retains both queues on failure"}]]
void capture_order() {
    input<8,1> a(0),b(0);
    madi::EXPECT!(!a.ui.stats().enabled);
    a.ingest({.time=10,.device=1,.source_time=9});
    b.ingest({.time=10,.device=2,.source_time=5});
    unsigned n=0;
    auto visit=[&](unsigned i,observation e) noexcept -> result<void> {
        if(i!=n++ || e.time!=10) return std::unexpected(error::unordered);
        return {};
    };
    madi::REQUIRE!(nangong::merge(a.gameplay,b.gameplay,10,visit)==2);
    a.ingest({.time=11,.device=1,.source_time=3});
    b.ingest({.time=12,.device=2,.source_time=20});
    auto fail=[](unsigned i,observation) noexcept -> result<void> {
        if(i) return std::unexpected(error::full);
        return {};
    };
    madi::EXPECT!(!nangong::merge(a.gameplay,b.gameplay,12,fail));
    madi::EXPECT!(a.gameplay.stats().pending==1 && b.gameplay.stats().pending==1);
    madi::EXPECT!(a.gameplay.stats().source_regressions==1 && b.gameplay.stats().future_sources==1);
    auto accept=[](unsigned,observation) noexcept -> result<void> {return {};};
    madi::EXPECT!(nangong::merge(a.gameplay,b.gameplay,12,accept)==2);
}
}

export namespace nangong_tests {
[[=madi::Suite{"input","hat bindings fire on their direction and adjacent diagonals"}]]
void hats() {
    madi::EXPECT!(hat_direction(0,0,7)==0 && hat_direction(7,0,7)==7 && hat_direction(8,0,7)==-1);
    madi::EXPECT!(hat_direction(1,1,8)==0 && hat_direction(0,1,8)==-1 && hat_direction(2,0,3)==4);
    state s{.id={0,1}};
    bindings<command> b;
    madi::REQUIRE!(b.assign(0,s.id).has_value());
    observation o{.device=s.id,.type=input_kind::hat,.code=5,.x=8,.low=0,.high=7};
    s.apply(o);
    madi::EXPECT!(s.axes[5]==-1 && b.discover(o,0,0,&s).error()==error::no_input);
    o.x=0;
    auto up=b.discover(o,0,0,&s);
    madi::REQUIRE!(up && up->type==signal::hat && up->code==5);
    binding right=*up;right.code=5+512*2;
    up->component=1;
    madi::REQUIRE!(b.bind(command::move,*up).has_value() && b.bind(command::move,right).has_value());
    for(int raw:{8,0,1,2,4,7,8}) {
        o.x=raw;s.apply(o);b.update(s,{},0,0);
        auto m=b.read(command::move);
        madi::EXPECT!(m.y==(raw==0 || raw==1 || raw==7?32767:0) && m.x==(raw==1 || raw==2?32767:0));
    }
    o.x=1;s.apply({.device=s.id,.type=input_kind::hat,.code=5,.x=8,.low=0,.high=7});
    madi::EXPECT!(b.discover(o,0,0,&s)->code==5+512);
}
[[=madi::Suite{"input","cross-device chords, cancellation, release and discovery"}]]
void chords() {
    bindings<command> b;
    state keyboard{.id={0,1}},pad{.id={1,2}};
    madi::REQUIRE!(b.assign(0,keyboard.id) && b.assign(1,pad.id));
    binding chord{.device=1,.code=2,.modifier=3,.type=signal::button,.modifier_device=0};
    madi::REQUIRE!(b.bind(command::select,chord).has_value());
    pad.buttons[2]=true;b.update(pad,{},0,0);
    madi::EXPECT!(!b.read(command::select).held);
    keyboard.keys[3]=true;b.update(keyboard,{},0,0);
    madi::EXPECT!(b.read(command::select).held);
    keyboard.keys[3]=false;b.update(keyboard,{},0,0);
    madi::EXPECT!(b.read(command::select,true).released);
    for(unsigned i=0;i<4;++i) {
        binding k{.code=std::uint16_t(i+10)};
        if(i>1) k.scale.gain=-1000;
        madi::REQUIRE!(b.bind(command::move,k).has_value());
        keyboard.keys[i+10]=true;b.update(keyboard,{},0,0);
        madi::EXPECT!(b.read(command::move).x==(i==3?0:32767));
    }
    observation e{.device=keyboard.id,.type=input_kind::key,.code=10};
    madi::EXPECT!(b.discover(e,0,0).error()==error::no_input);
    e.x=1;
    madi::EXPECT!(!b.discover(e,0,0,&keyboard) && b.discover(e,0,0));
    e.type=input_kind::mouse;e.code=2;
    madi::EXPECT!(!b.discover(e,0,0));
    e.code=4;
    madi::EXPECT!(b.discover(e,0,0)->code==1);
    b.detach(keyboard.id);
    madi::EXPECT!(!b.read(command::select).held);
}
[[=madi::Suite{"input","axis quarantine ends inside neutral band or across center"}]]
void neutral_band() {
    bindings<command> b;
    state s{.id={0,1}};
    madi::REQUIRE!(b.assign(0,s.id).has_value());
    madi::REQUIRE!(b.bind(command::move,{.type=signal::axis,.threshold=500,.neutral=300}).has_value());
    s.observed[0]=true;s.axes[0]=6000;b.baseline(s,0,0);
    b.update(s,{},0,0);
    madi::EXPECT!(!b.read(command::move).held);
    s.axes[0]=-5000;b.update(s,{},0,0);
    madi::EXPECT!(b.read(command::move).held);
    b.release(4);s.axes[0]=-280;b.update(s,{},0,0);
    s.axes[0]=-5000;b.update(s,{},0,0);
    madi::EXPECT!(b.read(command::move).held);
}
}

export namespace nangong_tests {
[[=madi::Suite{"input","bounded promotion preserves aim, history and secondary failure recovery"}]]
void tiered_clicks() {
    using collector=pointer_tick<2,4>;
    using codec=collector::tiers;
    auto aim=[](checkpoint p) noexcept {return std::pair{int(p.x),int(p.y)};};
    auto map=[](unsigned i) noexcept {return std::optional<unsigned>{i};};
    events<8> q;
    std::array<observation,8> scratch{};
    for(unsigned count=0;count<=6;++count) {
        q.reset();
        collector t;t.rebase({{0,1}});
        for(unsigned i=0;i<count;++i)
            madi::REQUIRE!(q.push({i+1,i+1,{0,1},input_kind::mouse,1u<<(i%2),3,-1}));
        auto p=t.collect_queue(q,std::span{scratch},0,10,aim,map,42);
        if(count>4) {
            madi::REQUIRE!(!p && p.error()==error::full && q.stats().pending==count);
            madi::EXPECT!(t.last_failure().tick==42 && t.last_failure().required==count);
            p=t.collect_queue(q,std::span{scratch},0,10,aim,map,42,overflow_policy::held_only);
            madi::REQUIRE!(p && p->discontinuity && t.discontinuities()==1);
        }
        madi::REQUIRE!(p && !q.stats().pending);
        auto in=codec::encode(p->packet);
        auto packet=codec::expand(in);
        madi::EXPECT!(codec::valid_input(in) && packet.x==int(count*3) && packet.held==count%2);
        madi::EXPECT!(in[0]==unsigned(count>2 && count<=4));
        if(count<=4) {
            action_history<8> h;
            madi::EXPECT!(std::visit([&](auto& v){return h.append(42,v).has_value();},p->packet));
            for(unsigned i=0;i<count;++i) madi::EXPECT!(packet.actions[i].x==int((i+1)*3));
        }
        in[0]^=1;
        madi::EXPECT!(!codec::valid_input(in));
    }
}
}

export namespace nangong_tests {
[[=madi::Suite{"network","tier lengths, immutable history and corrected state hashes"}]]
void transport() {
    using namespace nangong_fixture;
    static_assert(sunna::tagged_input<game>);
    static_assert(sizeof(packet_tiers<2,64>::input)<=sunna::single_input_limit);
    static_assert(sizeof(packet_tiers<2,128>::input)>sunna::single_input_limit);
    for(auto mode:{pattern::normal,pattern::burst,pattern::mixed}) {
        auto in=sample(3,mode);
        auto small=compact_shared::pack(in);
        madi::EXPECT!(compact_shared::valid_input(small) && compact_shared::unpack(small)==in);
        std::array<std::byte,sizeof(in)> storage{};
        auto wire=std::span{storage}.first(codec::input_bytes(in));
        sunna::write_input<game>(wire,in);
        std::span<const std::byte> bytes=wire;
        auto short_input=bytes.first(bytes.size()-1);
        game::input decoded{};
        madi::EXPECT!(!sunna::read_input<game>(short_input,decoded));
        madi::EXPECT!(sunna::read_input<game>(bytes,decoded) && bytes.empty() && decoded==in);
        auto verify=[&]<sunna::security S,class G>() {
            metrics a{},b{};
            if(!run<S,G>(2,1,a,mode) || !run<S,G>(2,1,b,mode)) return false;
            auto hash=[](const auto& s){return hoshino::state_hash128(std::as_bytes(std::span{&s,1}));};
            return a.final==b.final && hash(a.final)==hash(b.final) && a.replays==b.replays;
        };
        madi::EXPECT!((verify.template operator()<sunna::security::none,game>()));
        madi::EXPECT!((verify.template operator()<sunna::security::none,owner_game>()));
        madi::EXPECT!((verify.template operator()<sunna::security::aes128_gcm,game>()));
        madi::EXPECT!((verify.template operator()<sunna::security::aes128_gcm,owner_game>()));
        madi::EXPECT!((verify.template operator()<sunna::security::none,compact_shared>()));
        madi::EXPECT!((verify.template operator()<sunna::security::none,compact_owner>()));
        madi::EXPECT!((verify.template operator()<sunna::security::aes128_gcm,compact_shared>()));
        madi::EXPECT!((verify.template operator()<sunna::security::aes128_gcm,compact_owner>()));
    }
}
}

export namespace nangong_tests {
[[=madi::Suite{"capture","consumer restart snapshots held input before the first fresh record"}]]
void restart() {
    input<4,1> q(0,{},false,false);
    q.ingest({1,1,input_kind::mouse,1,10,20});
    madi::EXPECT!(!q.ui.stats().pending && !q.gameplay.stats().pending && q.latest({0,1})->x==10);
    q.gameplay.enable(true);
    physical_baseline<1> baseline;
    madi::EXPECT!(!q.read_baseline(false,baseline));
    q.ingest({2,1,input_kind::mouse,2,6,0});
    madi::REQUIRE!(q.read_baseline(false,baseline).has_value());
    madi::EXPECT!(baseline.controls[0].mouse==1 && baseline.motion[0].x==10 && q.gameplay.stats().pending==1);
    madi::EXPECT!(q.latest({0,1})->x==16);
}
}

export namespace nangong_tests {
struct pressure_sink {
    unsigned gameplay{},ui{},unknown{},full{};
    void on_trace(const diagnostic& d) noexcept {
        if(d.kind==anomaly::overflow) ++(d.ui?ui:gameplay);
        else if(d.kind==anomaly::unknown_device) ++unknown;
        else ++full;
    }
};
[[=madi::Suite{"capture","one pressure trace per consumer epoch and distinct device failures"}]]
void pressure() {
    pressure_sink sink;
    input<2,1> q(0,hoshino::trace_ref<diagnostic>::bind(sink),true,true);
    for(unsigned i=1;i<=10;++i) q.ingest({i,1,input_kind::mouse});
    madi::EXPECT!(sink.gameplay==1 && sink.ui==1 && q.ui.stats().dropped==8);
    q.ui.reset();
    for(unsigned i=11;i<=15;++i) q.ingest({i,1,input_kind::mouse});
    madi::EXPECT!(sink.gameplay==1 && sink.ui==2 && q.ui.stats().dropped==11);
    q.ingest({16,2,input_kind::key});q.ingest({17,2,input_kind::removal});
    madi::EXPECT!(sink.full==1 && sink.unknown==1);
}
[[=madi::Suite{"capture","consumer stalls, wrap and stale reservations never admit stale epochs"}]]
void wrap() {
    events<16> q;
    std::atomic<unsigned> stage{};
    std::atomic<bool> valid{true};
    std::jthread writer([&] {
        for(unsigned i=0;i<1024;++i) {
            while(stage.load()!=2*i) std::this_thread::yield();
            auto epoch=q.epoch_id();
            for(unsigned j=0;j<16;++j) if(!q.push({.time=i*16+j+1})) valid=false;
            stage.store(2*i+1);
            while(stage.load()==2*i+1) std::this_thread::yield();
            if(i%8==0 && !q.push({.time=0},0,nullptr,epoch)) valid=false;
        }
    });
    for(unsigned i=0;i<1024;++i) {
        while(stage.load()!=2*i+1) std::this_thread::yield();
        if(i%8==0) q.reset();
        else {
            unsigned expected=i*16;
            auto n=q.seal(expected+16,[&](observation e) noexcept -> result<void> {
                if(e.time!=++expected) valid=false;
                return {};
            });
            if(n!=16) valid=false;
        }
        stage.store(2*i+2);
    }
    writer.join();
    madi::EXPECT!(valid && q.stats().pending==0 && q.stats().dropped==0);
}
}

export namespace nangong_tests {
[[=madi::Suite{"input","indexed digital gains match transforms through live remapping"}]]
void remapping() {
    bindings<command,8> b;
    state a{.id={0,1}},k{.id={1,1}};
    madi::REQUIRE!(b.assign(0,a.id) && b.assign(1,k.id));
    std::mt19937 rng(105);
    binding m{.modifier=5,.threshold=12000,.release_threshold=3000,.modifier_device=1};
    for(unsigned i=0;i<10000;++i) {
        m.code=rng()%64;m.scale.gain=int(rng()%4000)-2000;
        if(!m.scale.gain) m.scale.gain=1;
        m.scale.dead=rng()%1000;m.scale.limit=40000;m.scale.curve=1+rng()%2;
        madi::REQUIRE!(b.rebind(0,command::move,m).has_value());
        a.keys[m.code]=rng()%2;k.keys[5]=rng()%2;
        b.update(a,{},0,0);b.update(k,{},0,0);
        auto expected=k.keys[5]?m.scale(a.keys[m.code]?32767:0):0;
        auto actual=b.read(command::move);
        madi::EXPECT!(actual.x==expected && actual.held==(std::abs(expected)>=m.threshold));
        binding axis{.type=signal::axis,.calibrated=1,.range={0,0,int(255+rng()%1024)}};
        madi::REQUIRE!(b.rebind(0,command::move,axis).has_value());
        a.observed[0]=true;a.axes[0]=rng()%256;
        b.update(a,{},0,0);b.update(k,{},0,0);
        madi::EXPECT!(b.read(command::move).x==axis.range(a.axes[0]));
    }
}
}

export namespace nangong_tests {
[[=madi::Suite{"network","variable-length coordinates round trip across signed limits"}]]
void wire_edges() {
    using C=nangong_fixture::codec;
    C::input prior{};prior[3]=50000;prior[4]=40000;
    for(unsigned n:{0,1,2,3,5,16}) for(int dx:{-32769,-32768,32767,32768}) {
        C::overflow p{};p.count=n;p.held=n%2;
        for(unsigned i=0;i<n;++i) p.actions[i]={i,std::uint16_t(i),std::uint16_t(i%2?0:32768),50000+dx,39999};
        C::input in{};in[0]=n>2;std::memcpy(in.data()+1,&p,sizeof p);
        std::array<std::byte,sizeof(in)> buf{};
        auto len=C::input_bytes(in,&prior);
        madi::REQUIRE!(len==(!n?16:std::in_range<std::int16_t>(dx)?24+8*n:16+12*n));
        auto bytes=std::span{buf}.first(len);
        C::write_wire(bytes,in,&prior);
        C::input out{};
        madi::EXPECT!(C::read_wire(bytes,out) && in==out);
        madi::EXPECT!(!C::read_wire(bytes.first(len-1),out));
    }
    // A corrupted count is rejected with or without history, including bit 31 set.
    for(auto count:{17u,0x80000000u,0x80000001u,~0u}) {
        C::input in{};in[2]=count;
        madi::EXPECT!(C::input_bytes(in)==0 && C::input_bytes(in,&prior)==0);
    }
}
}
