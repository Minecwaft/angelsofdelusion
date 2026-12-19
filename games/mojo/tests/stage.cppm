export module mojo_tests.stage;
import std;
import sunna;
import hoshino;
import hoshino.settings;
import mojo.stage;
import mojo.effects;
import mojo.assets;
import mojo.save;
import norma;
import mojo.coop;
import mojo.online;
import mojo.traffic;
import mojo.snapshot;
import mojo.input;
import madi.bench;
import madi;

export namespace mojo_tests::stage {
using namespace mojo::sim;
using namespace mojo::stage;
[[=madi::Suite{"coop","sealed guest and loopback traffic reconcile with MemoryBus"}]]
void traffic_accounting() {
    using namespace mojo::traffic;
    board b{};
    std::array<unsigned,4*600> bytes{};
    auto r=measure({},b,bytes);
    madi::REQUIRE!(r.ok && r.confirmed>590 && r.checks>600);
    auto &up=r.traffic.route[2][0];
    auto &down=r.traffic.route[0][2];
    madi::EXPECT!(r.traffic.route[1][0].seals && up.seals && down.seals);
    madi::EXPECT!(std::accumulate(bytes.begin()+1200,bytes.begin()+1800,0ull)==up.bytes);
    madi::EXPECT!(up.bytes==up.delivered && down.bytes==down.delivered);
    madi::EXPECT!(up.data==r.app[2][0].bytes+r.app[2][0].framing);
    madi::EXPECT!(down.data==r.app[0][2].bytes+r.app[0][2].framing);
    madi::EXPECT!(!r.server.send_errors && !r.guest.send_errors);
    madi::EXPECT!(up.largest>=316 && !r.server.malformed && !r.guest.malformed);
    trial stress{.ticks=10000,.link={.loss_ppm=50000,.latency=sunna::usec{12000},
        .jitter=sunna::usec{3000},.reorder_ppm=20000,.duplicate_ppm=10000}};
    auto x=measure(stress,b), y=measure(stress,b);
    auto packed=measure(stress,b,{},true);
    madi::REQUIRE!(x.ok && y.ok && x.confirmed>9990 && x.guest.resimulated_ticks);
    madi::EXPECT!(x.hash==y.hash && x.traffic.route[2][0].bytes==y.traffic.route[2][0].bytes);
    madi::EXPECT!(x.traffic.route[0][2].bytes==y.traffic.route[0][2].bytes && x.bus.lost && x.bus.duplicated);
    madi::REQUIRE!(packed.ok && packed.hash==x.hash && packed.applied==x.applied && packed.confirmed==x.confirmed);
    madi::EXPECT!(packed.server.inputs_missing==x.server.inputs_missing && packed.max_lag==x.max_lag);
    madi::EXPECT!(packed.traffic.route[2][0].bytes<x.traffic.route[2][0].bytes);
    for(unsigned lead:{0,2}) for(unsigned ms:{60,150,300}) {
        trial gap{.ticks=1200,.link={.latency=sunna::usec{30000}},.lead=lead,.gap_ms=ms};
        auto raw=measure(gap,b), tagged=measure(gap,b,{},true);
        madi::REQUIRE!(raw.ok && tagged.ok && raw.bus.partition_drops && tagged.bus.partition_drops);
        // Larger gaps change pacing and which inputs arrive. Each session
        // checks its own replay. Compare worlds only for identical tapes.
        if(ms==60) madi::EXPECT!(raw.applied==tagged.applied);
        if(raw.applied==tagged.applied) madi::EXPECT!(raw.hash==tagged.hash);
        madi::EXPECT!(tagged.missed_presses<=raw.missed_presses && tagged.wrong_input<=raw.wrong_input);
        madi::EXPECT!(tagged.p99_lag<=raw.p99_lag && tagged.confirmed==raw.confirmed);
    }
}

[[=madi::Suite{"coop","Golf direction and card probes distinguish both decoder boundaries"}]]
void traffic_golf() {
    using namespace mojo::traffic;
    board b{}; b.stages.resize(mojo::campaign::boards);
    for(unsigned bit:{mojo::pc::left,mojo::pc::right,mojo::pc::scorecard}) {
        trial q{.mode=workload::buttons,.ticks=240,.button=bit};
        auto in=sample(q,12,1,1);
        madi::REQUIRE!(G::valid_input(in) && !in.pad.valid_for(false));
        auto incoming=measure(q,b);
        auto fixed=measure(q,b,{},true);
        q.mode=workload::local_buttons;
        auto shared=measure(q,b);
        auto disclosed=measure(q,b,{},true);
        madi::REQUIRE!(fixed.ok && disclosed.ok && !fixed.server.malformed && !disclosed.guest.malformed);
        std::array<std::byte,compact_game::normal_bytes> wire{};
        compact_game::write_wire(wire,in,nullptr);
        G::input received{};
        madi::REQUIRE!(compact_game::read_wire(wire,received) && compact_game::valid_input(received));
        madi::EXPECT!(received.pad==in.pad && received.generation==in.generation);
        wire.back()=std::byte{1};
        madi::EXPECT!(!compact_game::read_wire(wire,received));
        madi::EXPECT!(!compact_game::read_wire(std::span(wire).first(12),received));
        madi::REQUIRE!(incoming.ok && shared.ok);
        madi::EXPECT!(!incoming.server.malformed && !incoming.guest.malformed && !incoming.missed_presses);
        madi::EXPECT!(!shared.guest.malformed && !shared.server.malformed);
        madi::EXPECT!(incoming.applied==fixed.applied && shared.applied==disclosed.applied);
        auto world=start(b,mojo::campaign::count);
        world.flow=phase::playing;
        G::state s{};s.level=&b;s.begin(world,3);
        std::array<G::input,2> inputs{G::input{in.pad,s.generation}};
        G::step(s,inputs,1);
        if(bit==mojo::pc::scorecard) madi::EXPECT!(s.world.flow==phase::golf_card);
        else madi::EXPECT!(s.world.golf.tee==(bit==mojo::pc::left?2:1));
        in.pad.x=.5f;
        madi::EXPECT!(!G::valid_input(in));
        in.pad.x=0; in.pad.reserved[2]=1;
        madi::EXPECT!(!G::valid_input(in));
    }
}
[[=madi::Suite{"coop","compact input accepts every Golf button subset and rejects mixed or damaged records"}]]
void compact_flags() {
    using namespace mojo::traffic;
    using codec=compact_game;
    std::array<std::byte,codec::normal_bytes> wire{};
    // Enumerate set bits independently of both compiler primitives.
    auto buttons=[](unsigned value) {
        std::uint16_t result{};
        for(unsigned m=mask;m;m&=m-1,value>>=1)
            if(value&1) result|=m&-m;
        return result;
    };
    for(unsigned bits=0;bits<2048;++bits) {
        G::input v{{.held=buttons(bits),.pressed=buttons(bits>>5),
                    .golf_axes={0,255},.golf_yaw=35999,.cancel_swing=std::uint8_t(bits>>10)},~0u};
        G::input got{};
        codec::write_wire(wire,v,nullptr);
        madi::REQUIRE!(wire[5]==std::byte(bits&255u) && wire[6]==std::byte(bits>>8));
        madi::REQUIRE!(codec::read_wire(wire,got) && codec::valid_input(got));
        madi::REQUIRE!(got.pad==v.pad && got.generation==v.generation);
    }
    G::input bad{};
    bad.pad.cancel_swing=1;bad.pad.x=.5f;
    madi::EXPECT!(!codec::valid_input(bad));
    bad.pad.cancel_swing=0;bad.pad.x=std::numeric_limits<float>::infinity();
    madi::EXPECT!(!codec::valid_input(bad));
    wire[4]=std::byte{127};
    madi::EXPECT!(!codec::read_wire(wire,bad));
}
[[=madi::Suite{"stage", "campaign indices exclude multiplayer and Golf and preserve save identities"}]]
void campaign_ids() {
    using namespace mojo::save;
    best_times times;
    for (unsigned i=0; i<mojo::campaign::count; ++i) {
        unsigned world = mojo::campaign::world(i), n = mojo::campaign::number(i);
        madi::EXPECT!(mojo::campaign::index(world,n)==i);
        campaign c{world,n};
        c.unlocked = n;
        c.total_ms = 15000;
        c.world_ms = 5000;
        c.balls = 0x1ff0;
        c.selected = 3;
        auto bytes = codec<campaign>::encode(c);
        madi::REQUIRE!(bytes);
        madi::EXPECT!(codec<campaign>::decode(*bytes)==c);
        times.stage(i) = {i+1,200,300};
    }
    times.cleared = 1;
    times.golf_award = 3;
    auto image = codec<best_times>::encode(times);
    madi::REQUIRE!(image);
    madi::EXPECT!(codec<best_times>::decode(*image)==times);
    for (unsigned i=0;i<100;++i)
        madi::EXPECT!(times.stage(i)[0]==i+1);
    madi::EXPECT!(!mojo::campaign::valid(1,12) && !mojo::campaign::valid(11,1));
    madi::EXPECT!(mojo::campaign::valid(10,1) && !mojo::campaign::valid(10,2));
    campaign c{2,1};
    c.selected = 2;
    madi::EXPECT!(!c.valid());
    c.balls = 128;
    madi::EXPECT!(c.valid());
    c.balls |= 8192;
    madi::EXPECT!(!c.valid());
}
[[=madi::Suite{"stage", "bonus ball tiers persist between worlds and select only earned effects"}]]
void ball_awards() {
    World w{};
    constexpr unsigned expected[]{3558,3560,3559,3561,3561,3561,3561,3561,3561};
    for (unsigned i=0; i<9; ++i) {
        w.goal.stage = static_cast<unsigned char>(i*11+10);
        w.result.bonus = 7;
        madi::EXPECT!(!award_ball(w));
        w.result.bonus = 15;
        madi::EXPECT!(award_ball(w)==expected[i]);
    }
    madi::EXPECT!(w.mods.bonus==0x1ff0);
    w.selected=2;
    madi::EXPECT!(w.has(0x100) && w.has(0x200) && !w.has(0x20));
    w.selected=3;
    madi::EXPECT!(w.has(0x800) && w.has(0x1000) && !w.has(0x200));
}
[[=madi::Suite{"stage", "magnetic falloff and powers are independent of actor order"}]]
void magnetic_fields() {
    World w{};
    field(w,w,{100,0,0},-7000);
    madi::EXPECT!(w.velocity.x>0 && w.velocity.y==0);
    auto v = w.velocity.x;
    w.velocity = {};
    w.active=effect::magnet;
    field(w,w,{100,0,0},-7000);
    madi::EXPECT!(w.velocity.x==v*2.5f);
    w.active=effect::demagnetize;
    w.velocity = {};
    field(w,w,{100,0,0},7000);
    madi::EXPECT!(w.velocity.x==0);
    w.active=effect::none;
    field(w,w,{500,0,0},-7000);
    madi::EXPECT!(w.velocity.x==0);
    field(w,w,{1,0,0},7000);
    madi::EXPECT!(w.velocity.x<0);
}
[[=madi::Suite{"stage","field force follows the steering speed limit and skips recorded controls"}]]
void field_order() {
    board b{};
    auto &l=b.stages[0].layout;
    l.repulsion=7000;
    l.attraction=-7000;
    l.elements={{{},22},{{200,0,0},21}};
    l.initial={100,0,0};
    madi::REQUIRE!(l.link_actors());
    TickEvents e{};
    auto w=start(b);
    w.velocity.x=51;
    step(w,b,{},e);
    madi::EXPECT!(std::abs(w.velocity.x-50.7f)<.0001f && std::abs(w.position.x-125.35f)<.0001f);
    b.recording.resize(1);
    w=start(b);
    step(w,b,{},e);
    madi::EXPECT!(w.velocity.x==0 && w.position.x==100);
}
[[=madi::Suite{"stage","permanent shield preserves pickups according to the hazard"}]]
void hazard_immunity() {
    StageLayout l{};
    for (unsigned kind:{7u,8u,9u,10u,11u,12u}) {
        l.elements={{{},kind}};
        World w{};
        w.selected=3;
        w.mods.bonus=0x800;
        w.active=effect::spectrum;
        TickEvents e{};
        pickup(w,w,l,0,e);
        madi::EXPECT!(w.has(0x800) && w.broken.test(0) && e.action_sound==3534);
        madi::EXPECT!(w.active==((kind==8 || kind==11) ? effect::none : effect::spectrum));
    }
}
[[=madi::Suite{"stage","random hazard restores its choice and cue from the saved sequence"}]]
void random_hazard_replay() {
    // No reviewed board places kind 13. Exercise the native selection
    // and rollback contract independently of the PS2 random stream.
    StageLayout l{};
    l.elements={{{},unsigned(element_kind::random_hazard)}};
    constexpr std::array<unsigned,7> cues{0,3540,3538,3539,3536,3537,3541};
    unsigned seen=0;
    World w{};
    for (unsigned i=0;i<128;++i) {
        w.active=effect::none;
        w.broken={};
        auto restored=std::bit_cast<World>(std::bit_cast<solo::image>(w));
        TickEvents e{},again{};
        pickup(w,w,l,0,e);
        pickup(restored,restored,l,0,again);
        auto choice=unsigned(w.active);
        madi::REQUIRE!(choice && choice<cues.size());
        madi::EXPECT!(w==restored && e==again && w.broken.test(0) && e.action_sound==cues[choice]);
        seen|=1u<<choice;
    }
    madi::EXPECT!(seen==0x7e);
}
[[=madi::Suite{"stage", "each directional barrier accepts just its marked face"}]]
void directions() {
    constexpr point normals[]{{0,1,0},{1,0,0},{0,-1,0},{-1,0,0}};
    for (unsigned i=0;i<4;++i)
        for (unsigned j=0;j<4;++j) {
            for (unsigned turn=0;turn<4;++turn) {
                madi::EXPECT!(open_side({{},31+i,90.f*turn},normals[j])==((i+turn)%4==j));
                madi::EXPECT!(open_side({{},42+i,90.f*turn},normals[j])==((i+turn+2)%4==j));
            }
        }
    madi::EXPECT!(open_side({{},35},{0,0,1}));
    madi::EXPECT!(!open_side({{},42},{0,0,1}));
    // The bevel changes elevation without changing the horizontal heading.
    madi::EXPECT!(open_side({{},42,15},direction(264.f)+point{0,0,1}));
    madi::EXPECT!(!open_side({{},42,15},direction(266.f)));
}
[[=madi::Suite{"stage", "hazard shield, enemy kill, death and platform reversal"}]]
void campaign_interactions() {
    StageLayout l{};
    l.elements = {{{},37},{{},10},{{},40},{{},36},{{},6}};
    l.death_cost = 60;
    World w{};
    TickEvents e{};
    pickup(w,w,l,0,e);
    madi::EXPECT!(w.active==effect::shield && e.action_sound==3534);
    pickup(w,w,l,1,e);
    madi::EXPECT!(w.active==effect::none && w.broken.test(1));
    pickup(w,w,l,2,e);
    e = {}; // step() starts each update with empty events.
    enemy_contact(w,w,l,3,e);
    madi::EXPECT!(w.broken.test(3) && e.action_sound==3503 && !w.respawn);
    pickup(w,w,l,4,e);
    madi::EXPECT!(w.respawn && w.energy.spent==60000 && !w.broken.test(4));
    platform_path path{};
    path.count=2;
    path.nodes[1].x=100;
    path.rate=1;
    platform_motion platform{};
    advance_platform(platform,path);
    madi::EXPECT!(platform.position.x==50);
    advance_platform(platform,path);
    madi::EXPECT!(platform.node==1 && platform.position.x==100);
    advance_platform(platform,path);
    madi::EXPECT!(platform.delta.x==-50 && platform.position.x==50);
}
[[=madi::Suite{"stage","marble meets the current patrol before the patrol moves"}]]
void enemy_order() {
    board b{};
    auto &l=b.stages[0].layout;
    l.enemy_speed=10;
    l.initial={52,0,0};
    l.elements={{{},23}};
    madi::REQUIRE!(l.link_actors());
    auto w=start(b);
    TickEvents e{};
    step(w,b,{},e);
    madi::EXPECT!(!e.shatter && w.enemies[0].position.x==5);
    step(w,b,{},e);
    madi::EXPECT!(e.shatter && w.respawn==60 && w.enemies[0].position.x==10);
    w=start(b);
    w.velocity.x=-8;
    w.active=effect::killer;
    step(w,b,{},e);
    madi::EXPECT!(w.broken.test(0) && !w.enemies[0].age && !e.shatter);
}
[[=madi::Suite{"stage","patrol crosses an infuser and reverses at a solid barrier"}]]
void patrol_obstacles() {
    board b{};
    auto &l=b.stages[0].layout;
    l.enemy_speed=10;
    l.elements={{{},23},{{50,0,0},17},{{100,0,0},14}};
    auto w=start(b);
    auto &patrol=w.enemies[0];
    advance_enemy(w,l,0);
    madi::EXPECT!(patrol.position.x==5 && patrol.velocity.x==10);
    for (unsigned i=0;i<10;++i) advance_enemy(w,l,0);
    madi::EXPECT!(patrol.position.x==55 && patrol.velocity.x==-10);
}
[[=madi::Suite{"stage","offline patrol advances sixty times per simulated second at different render rates"}]]
void enemy_cadence() {
    board b{};
    auto &l=b.stages[0].layout;
    l.enemy_speed=10;
    l.elements={{{500,0,0},24}};
    madi::REQUIRE!(l.link_actors());
    for (unsigned fps:{30u,60u,144u,360u}) {
        auto host=open_host();
        madi::REQUIRE!(host.has_value());
        auto session=bind_stage(*host,b);
        madi::REQUIRE!(session.has_value());
        unsigned updates=0;
        for (unsigned frame=0;frame<=fps;++frame) {
            sunna::usec now{frame*1000000ull/fps};
            for (unsigned burst=0;burst<8;++burst) {
                if (!session->update(now,[](const auto &) noexcept {})) break;
                ++updates;
            }
        }
        auto &enemy=std::as_const(*session).state().world.enemies[0];
        madi::EXPECT!(updates==60 && enemy.age==60 && enemy.position.y==300);
    }
}
[[=madi::Suite{"coop","guard tracks the nearest eligible partner once per tick"}]]
void team_guard() {
    board b{};
    auto &l=b.stages[0].layout;
    l.guard_range=180;
    l.guard_speed=20;
    l.elements={{{},36}};
    l.initial={160,0,0};
    madi::REQUIRE!(l.link_actors());
    party<2> team{};
    team.level=&b;
    team.begin(start(b),3);
    team.balls[1].position={-120,0,0};
    std::array<mojo::input_packet,2> pads{};
    team.advance(pads);
    auto &guard=team.world.enemies[0];
    madi::EXPECT!(guard.age==1 && std::abs(guard.position.x+10)<.001f);
    team.balls[1].respawn=30;
    team.advance(pads);
    madi::EXPECT!(guard.age==2 && std::abs(guard.position.x)<.001f);
}
[[=madi::Suite{"stage","smart guard waits after losing sight and reverse cancels itself"}]]
void guard_return() {
    StageLayout l{};
    l.elements = {{{},36},{{},10},{{},10}};
    l.guard_range=150;
    l.guard_speed=10;
    World w{};
    TickEvents e{};
    w.position.x=110;
    advance_enemy(w,l,0);
    auto &guard=w.enemies[0];
    auto pos=guard.position;
    madi::EXPECT!(pos.x>0 && guard.returning==10 && guard.roll[1]!=0);
    // Outside the spawn radius but still within 150 of the moving actor.
    w.position.x=151;
    for (unsigned i=0;i<10;++i) advance_enemy(w,l,0);
    madi::EXPECT!(guard.position==pos && !guard.returning);
    advance_enemy(w,l,0);
    madi::EXPECT!(guard.position.x<pos.x);
    // A stationary guard outside its home range can still be touched.
    board b{};
    b.stages[0].layout=l;
    madi::REQUIRE!(b.stages[0].layout.link_actors());
    auto waiting=start(b);
    waiting.position.x=151;
    waiting.enemies[0].position.x=120;
    waiting.enemies[0].returning=10;
    TickEvents hit{};
    step(waiting,b,{},hit);
    madi::EXPECT!(hit.shatter && waiting.enemies[0].returning==9);
    pickup(w,w,l,1,e);
    madi::EXPECT!(w.active==effect::reverse && e.action_sound==3539);
    pickup(w,w,l,2,e);
    madi::EXPECT!(w.active==effect::none && e.action_sound==3539);
}
[[=madi::Suite{"stage","falls spend grid energy and keep collected progress until exhaustion"}]]
void fall_recovery() {
    board b{};
    auto &layout = b.stages[0].layout;
    layout.elements.resize(9);
    layout.health=120;
    layout.death_cost=60;
    layout.initial={100,200,250};
    World w=start(b);
    w.position.z=-601;
    w.result.bonus=4;
    w.broken.set(8);
    TickEvents e{};
    step(w,b,{},e);
    madi::REQUIRE!(e.fell && e.shatter && e.sound==3514 && w.flow==phase::playing);
    madi::EXPECT!(w.energy.spent==60000+increment && w.respawn);
    for (unsigned i=0;i<100 && w.respawn;++i) step(w,b,{},e);
    madi::EXPECT!(e.relocated && w.position==layout.initial && w.broken.test(8) && w.result.bonus==4);
    w.position.z=-601;
    step(w,b,{},e);
    madi::EXPECT!(e.fell && w.energy.spent==w.energy.limit && w.flow==phase::game_over);
    step(w,b,{},e);
    madi::EXPECT!(!e.shatter && !e.sound);
}
using blob = std::vector<std::byte>;
void put(blob &d, unsigned offset, unsigned word) { std::memcpy(d.data() + offset, &word, 4); }
[[=madi::Suite{"stage", "grid light vectors and BGR channels"}]] void grid_lights() {
    blob header(92);
    put(header, 60, std::bit_cast<unsigned>(-.5f));
    put(header, 76, 0xff696964);
    put(header, 88, 0x002d2d28);
    auto lights = lighting::parse(header);
    madi::REQUIRE!(lights.has_value());
    madi::EXPECT!(lights->direction[1].z == -.5f);
    madi::EXPECT!(lights->color[0] == point(105, 105, 100));
    madi::EXPECT!(lights->color[3] == point(45, 45, 40));
    put(header, 60, 0x7fc00000);
    madi::EXPECT!(!lighting::parse(header));
    put(header, 60, 0);
    header.pop_back();
    madi::EXPECT!(!lighting::parse(header));
}
[[=madi::Suite{"stage", "camera axis order and original projection scale"}]] void projection() {
    using mojo::effects::view_basis;
    auto p = view_basis::from(0, 0, 90).project({3, 5, 7}, {1, 2, 3}, 600);
    madi::EXPECT!(squared(p - point{3, -11.2f, 603}) < 1e-8f);
    p = view_basis::from(90, 30, 90).project({2, 0, 4}, {}, 10);
    madi::EXPECT!(squared(p - point{3, -9.699485f, 12}) < 1e-8f);
}
[[=madi::Suite{"stage", "world one environment orientation and interpolation"}]] void environment_pose() {
    mojo::effects::environment sky;
    for (unsigned i = 0; i < 86; ++i)
        sky.tick({.025f, .025f, .025f}, true, false);
    constexpr point rates{0, .015f, 0};
    for (unsigned i = 0; i < 1151; ++i)
        sky.tick(rates, false, i == 0);
    auto previous = sky.asteroids(1);
    auto moon = sky.moon_rock(1);
    sky.tick(rates, false, false);
    madi::EXPECT!(std::abs(sky.backdrop - 2.14999747) < .00001);
    madi::EXPECT!(sky.asteroids(0) == previous && sky.moon_rock(0) == moon);
    constexpr mojo::effects::rotation belt{.05273705f, .01054738f, .05273705f, .99716657f};
    constexpr mojo::effects::rotation rock{.1152004f, .1152004f, .1152004f, .9799079f};
    // The original repeatedly multiplies quaternions. Compare the unit
    // orientations used by the shader, removing accumulated scale drift.
    float norm = std::sqrt(3 * rock[0] * rock[0] + rock[3] * rock[3]);
    for (unsigned i = 0; i < 4; ++i) {
        madi::EXPECT!(std::abs(sky.asteroids(1)[i] - belt[i]) < .00001f);
        madi::EXPECT!(std::abs(sky.moon_rock(1)[i] - rock[i] / norm) < .00001f);
    }
    sky.tick(rates, false, true);
    madi::EXPECT!(sky.rocks == 0 && sky.belt_light > 17 && sky.moon_rock(0) == sky.moon_rock(1));
}
[[=madi::Suite{"stage", "red burst motion capacity expiry and deterministic culling"}]] void bursts() {
    mojo::effects::explosions fx{};
    madi::REQUIRE!(fx.spawn({5,6,7}));
    auto &p=fx.slots[0].particles[0];
    madi::EXPECT!(fx.random.state!=1 && p.lifetime==1313 && p.length()==2 && p.opacity()==1);
    fx.tick();
    auto head=p.sample(0);
    madi::EXPECT!(p.age==10 && p.length()==4 && p.sample(1)==head*.5f && !squared(p.sample(2)));
    for (unsigned i=1;i<15;++i)
        madi::REQUIRE!(fx.spawn({float(i),0,0}));
    auto seed=fx.random.state;
    madi::EXPECT!(!fx.spawn({}) && fx.random.state==seed);
    auto copy=fx;
    auto run=[](mojo::effects::explosions &bursts) {
        unsigned long long checksum=0;
        for(unsigned i=0;i<10000;++i) {
            if(i%17==0 && i<9800)
                bursts.spawn({float(i),0,0});
            bursts.tick();
            unsigned drawn=0;
            bursts.draw(.5f,[&](point pos,float radius,float alpha) {
                ++drawn;
                checksum=checksum*31+std::bit_cast<unsigned>(pos.x+pos.y+pos.z+radius+alpha);
            });
            if(drawn>bursts.size())
                return 0ull;
        }
        return checksum;
    };
    unsigned long long a{},b{};
    auto audit=madi::bench::count([&]{a=run(fx);b=run(copy);});
    madi::REQUIRE!(audit && audit->allocations_tracked);
    madi::EXPECT!(!audit->allocations && a && a==b && fx.random.state==copy.random.state);
    madi::EXPECT!(!fx.size() && fx.spawn({}));
}
[[=madi::Suite{"stage", "marble orbit planes trail order and allocation bounds"}]] void orbits() {
    marble_effect fx{};
    fx.tick({1,2,3});
    madi::EXPECT!(fx.samples==3 && fx.center_count==1 && fx.angles[0]==7.2f);
    auto first = fx.trails[0][0];
    madi::EXPECT!(std::abs(first.x-28.278f)<.001f && std::abs(first.y-3.472f)<.001f && first.z==0);
    madi::EXPECT!(fx.trails[1][0].z<0 && fx.trails[4][0].z>0);
    madi::EXPECT!(fx.trails[3][0].z<0 && fx.trails[6][0].z>0);
    fx.tick({4,5,6});
    madi::EXPECT!(fx.trails[0][3]==first && fx.centers[1].x==1 && fx.centers[0].x==4);
    auto audit = madi::bench::count([&] {
        for (unsigned i=0;i<10000;++i)
            fx.tick({float(i),0,0});
    });
    madi::REQUIRE!(audit && audit->allocations_tracked);
    madi::EXPECT!(!audit->allocations && fx.samples==50 && fx.center_count==50);
    madi::EXPECT!(fx.centers[49].x==9950 && fx.centers[50].x==9949);
    auto reconstructed = fx;
    reconstructed.reconstruct();
    for (unsigned i=0;i<fx.count;++i)
        for (unsigned j=0;j<fx.length;++j) {
            auto delta = fx.trails[i][j]-reconstructed.trails[i][j];
            madi::EXPECT!(squared(delta)<.0001f);
        }
    fx = {};
    madi::EXPECT!(!fx.samples && !fx.center_count && !fx.pulse && fx.angles[3]==270);
}
[[=madi::Suite{"stage", "VIF bounds strip restart and index winding"}]] void mesh() {
    blob data(224 + 32 + 32 + 16 + 4 * 48 + 16);
    put(data, 0, 1);
    put(data, 12, 224);
    put(data, 16, 1);
    put(data, 212, 288);
    put(data, 236, 0x6c108000);
    put(data, 240, 2);
    put(data, 244, 15);
    put(data, 256, 1);
    put(data, 260, 0x10000000);
    put(data, 264, 14);
    put(data, 280, 6);
    put(data, 288, 0x8004);
    put(data, 292, 0x303e4000);
    put(data, 296, 0x512);
    for (unsigned i = 0; i < 4; ++i)
        put(data, 312 + 48 * i, i < 2 ? 0x3f808000 : 0x3f807fff);
    put(data, 496, 0x17000000);
    auto m = StageGeometry::parse(data);
    madi::REQUIRE!(m);
    std::array<unsigned, 6> expected{0, 1, 2, 2, 1, 3};
    madi::EXPECT!(std::ranges::equal(m->indices,expected));
    madi::EXPECT!(m->batches.size()==1 && m->batches.front().count==6);
    for (unsigned n = 0; n < data.size(); ++n)
        madi::EXPECT!(!StageGeometry::parse(std::span(data).first(n)));
    put(data, 288, 0xffff);
    madi::EXPECT!(!StageGeometry::parse(data));
    put(data, 288, 0x8004);
    put(data, 312, 0x3f807fff);
    madi::EXPECT!(!StageGeometry::parse(data));
    put(data, 312, 0x3f808000);
    put(data, 336, 0x7f800000);
    madi::EXPECT!(!StageGeometry::parse(data));
    put(data, 0, 0xffffffff);
    madi::EXPECT!(!StageGeometry::parse(data));
}
[[=madi::Suite{"stage", "GS pixel and palette permutations"}]] void indexed() {
    blob pixels(256), palette(1024), dest(1024);
    pixels[4] = std::byte{8};
    pixels[17] = std::byte{16};
    palette[64] = std::byte{77};
    palette[32] = std::byte{42};
    mojo::assets::Texture t{16, 16, 16, 19, 129, pixels, palette};
    madi::REQUIRE!(t.rgba8(dest));
    madi::EXPECT!(dest[4]==std::byte{77} && dest[128]==std::byte{42});
    madi::EXPECT!(!t.rgba8(std::span(dest).first(1023)));
}
[[=madi::Suite{"stage", "save schema checksum truncation and type isolation"}]] void saves() {
    using namespace mojo::save;
    campaign original{1, 1};
    auto file = codec<campaign>::encode(original);
    madi::REQUIRE!(file);
    madi::EXPECT!(codec<campaign>::decode(*file)==original);
    madi::EXPECT!(!codec<preferences>::decode(*file));
    for (unsigned i = 0; i < file->size(); ++i) {
        madi::EXPECT!(!codec<campaign>::decode(std::span(*file).first(i)));
        (*file)[i] ^= std::byte{1};
        madi::EXPECT!(!codec<campaign>::decode(*file));
        (*file)[i] ^= std::byte{1};
    }
    original.turbo = 13;
    madi::EXPECT!(!codec<campaign>::encode(original));
    struct original_slot {
        unsigned world, stage, mode, players;
        float energy, turbo;
        unsigned bonus, best_ms, unlocked;
    };
    auto slot = hoshino::settings<original_slot,1>::save({1,8,0,1,4120.f,3.f,5,9200,8});
    auto loaded = codec<campaign>::schema::load(slot);
    madi::REQUIRE!(loaded && loaded->valid());
    madi::EXPECT!(loaded->stage==8 && loaded->energy==4120.f && loaded->bonus==5 && !loaded->balls &&
                  !loaded->selected && !loaded->world_ms && !loaded->total_ms);
    struct old_preferences {
        unsigned music, effects, invert_y;
    };
    auto old = hoshino::settings<old_preferences, 1>::save({2, 7, 1});
    auto migrated = codec<preferences>::schema::load(old);
    madi::REQUIRE!(migrated);
    madi::EXPECT!(migrated->sensitivity==10 && !migrated->mouse_y && migrated->stage_help==1 && migrated->music==2 && migrated->effects==7 && migrated->invert_y);
    madi::EXPECT!(migrated->vibration==1 && !migrated->autosave && migrated->spatial_audio==1);
    madi::EXPECT!(migrated->vsync && !migrated->fps && migrated->aa==antialias::off &&
                  migrated->display()==display_options{});
    // The old image has a 12-byte header and three 16-byte unsigned records.
    // Duplicating a field, even an unknown one, must fail before publication.
    auto duplicate=old;
    std::copy_n(duplicate.begin()+12,4,duplicate.begin()+28);
    madi::EXPECT!(!codec<preferences>::schema::load(duplicate));
    auto incompatible=old;
    incompatible[16]^=std::byte{1};
    madi::EXPECT!(!codec<preferences>::schema::load(incompatible));
    struct future_preferences {unsigned sensitivity,additional_field,mouse_y;};
    auto future=hoshino::settings<future_preferences,1>::save({14,999,1});
    auto compatible=codec<preferences>::schema::load(future);
    madi::EXPECT!(compatible && compatible->sensitivity==14 && compatible->mouse_y && !compatible->invert_y);
    std::copy_n(future.begin()+28,4,future.begin()+44);
    madi::EXPECT!(!codec<preferences>::schema::load(future));
    preferences prefs{2, 7, 1, 0, 0, 1, 0, 19, 1};
    prefs.endpoint={123,456};
    prefs.apply({window_mode::windowed,1280,720,ratio::ultra});
    prefs.framerate=limit(165);prefs.fps=1;prefs.vsync=0;prefs.aa=antialias::edge;
    auto edge=codec<preferences>::encode(prefs);
    madi::REQUIRE!(edge && unsigned(prefs.aa)==1 && codec<preferences>::decode(*edge)==prefs);
    prefs.aa=antialias(4);
    madi::EXPECT!(!prefs.valid());
    prefs.aa=antialias::ssaa;
    madi::EXPECT!(prefs.valid());
    prefs.aa=antialias::hybrid;
    auto bad=prefs;bad.framerate=limit(61);
    madi::EXPECT!(!bad.valid());
    bad=prefs;bad.aspect=mojo::save::ratio(5);
    madi::EXPECT!(!bad.valid());
    bad=prefs;bad.height=0;
    madi::EXPECT!(!bad.valid());
    auto options = codec<preferences>::encode(prefs);
    madi::REQUIRE!(options);
    madi::EXPECT!(codec<preferences>::decode(*options)==prefs);
    // Schema evolution: a file written before `cleared` and `golf_award` loads them empty.
    struct old_best_times {
        std::array<std::array<unsigned, 3>, mojo::campaign::count> stages{};
    };
    old_best_times legacy{};
    legacy.stages[0] = {7100, 8200, 0};
    legacy.stages[10] = {9300, 0, 0};
    auto upgraded_times = hoshino::settings<best_times, 1>::load(hoshino::settings<old_best_times, 1>::save(legacy));
    madi::REQUIRE!(upgraded_times && upgraded_times->valid());
    madi::EXPECT!(upgraded_times->stage(0)[1]==8200 && upgraded_times->stage(10)[0]==9300 &&
                  !upgraded_times->stage(2)[0] && !upgraded_times->cleared && !upgraded_times->golf_award);
    auto times_file = codec<best_times>::encode(*upgraded_times);
    madi::REQUIRE!(times_file.has_value());
    madi::EXPECT!(codec<best_times>::decode(*times_file)==*upgraded_times);
    campaign max_campaign{1, 11, 0, 1, 12345.f, 4.f, 15, 0, 11};
    auto encoded_campaign = codec<campaign>::encode(max_campaign);
    madi::REQUIRE!(encoded_campaign);
    madi::EXPECT!(codec<campaign>::decode(*encoded_campaign)==max_campaign);
    max_campaign.stage = 12;
    madi::EXPECT!(!codec<campaign>::encode(max_campaign));
    max_campaign.stage = 11;
    max_campaign.bonus = 16;
    madi::EXPECT!(!codec<campaign>::encode(max_campaign));
}
[[=madi::Suite{"stage", "every immediate cue of one update plays in call order"}]] void cue_queue() {
    TickEvents e{};
    e.play(3527);
    e.play(0);
    e.play(3517);
    for (unsigned i = 0; i < 8; ++i)
        e.play(3510);
    madi::EXPECT!(e.action_sound==3527 && e.queued_count==6 && e.queued[0]==3517 && e.queued[5]==3510);
}
[[=madi::Suite{"stage", "turbo edge brake recovery and title input"}]] void actions() {
    board b{};
    auto w = start(b);
    w.flow = phase::title;
    TickEvents e{};
    step(w, b, {16384, 16384}, e);
    madi::EXPECT!(w.flow==phase::closing && !w.ms && !w.used);
    step(w, b, {16384}, e);
    madi::EXPECT!(!w.used);
    w.heading = 90;
    powers(w,w, {16384, 16384}, e);
    madi::EXPECT!(w.used==1 && w.velocity.x==10 && e.action_sound==3527);
    w.grounded=1;
    powers(w,w, {8192, 8192}, e);
    madi::EXPECT!(std::abs(w.velocity.x-9.025f)<.0001f && e.brake_sound);
    for (unsigned i = 0; i < 334; ++i)
        powers(w,w, {}, e);
    madi::EXPECT!(!w.used);
}
[[=madi::Suite{"stage", "steering precedes camera turbo and brake latches"}]] void steering() {
    board b{};
    b.stages[0].layout.initial = {0, 0, 400};
    auto w = start(b);
    w.yaw = 0;
    TickEvents e{};
    mojo::input_packet turn{16384, 16384, 0, {255, 128, 255, 128}};
    step(w, b, turn, e);
    madi::EXPECT!(w.velocity.x>10.11f && w.velocity.y==0 && w.heading==90 && w.yaw>350);
    madi::EXPECT!(w.boosted && e.action_sound==3527 && w.used==1);
    step(w, b, turn.held_only(), e);
    madi::EXPECT!(!e.action_sound && w.used==1 && w.velocity.y>0);
    step(w, b, {}, e);
    madi::EXPECT!(!w.boosted && w.heading<90 && w.heading>89);
    w = start(b);
    w.yaw = 0;
    mojo::input_packet brake{8192, 8192, 0, {255, 128, 128, 128}};
    step(w, b, brake, e);
    float x = w.velocity.x;
    madi::EXPECT!(x>0 && !e.brake_sound && w.braking);
    step(w, b, brake.held_only(), e);
    madi::EXPECT!(!e.brake_sound && w.velocity.x==x);
    float held = w.velocity.x;
    brake.held = brake.pressed = 0;
    brake.released = 8192;
    step(w, b, brake, e);
    madi::EXPECT!(!w.braking && w.velocity.x==held);
    step(w, b, brake.held_only(), e);
    madi::EXPECT!(w.velocity.x>held);
}
[[=madi::Suite{"stage","air brake locks steering but waits for floor contact to slow the ball"}]]
void air_brake() {
    board b{};
    b.stages[0].layout.initial={0,0,400};
    auto w=start(b);
    w.velocity={10,-5,-3};
    w.speed=11;
    w.block_top=1;
    auto free=w;
    TickEvents e{},other{};
    for(unsigned i=0;i<12;++i) {
        step(w,b,{8192},e);
        step(free,b,{},other);
        madi::REQUIRE!(w.position==free.position && w.velocity==free.velocity && w.braking);
        madi::REQUIRE!(!e.brake_sound && !e.brake_sparks);
    }
    w.grounded=1;
    powers(w,w,{8192},e);
    madi::EXPECT!(w.velocity.x==9.5f && w.velocity.y==-4.75f && w.velocity.z==free.velocity.z);
    madi::EXPECT!(e.brake_sparks==1 && e.brake_sound);
}
[[=madi::Suite{"stage", "cached speed gates turbo and independent power cues"}]] void power_limits() {
    World w{};
    TickEvents e{};
    w.velocity = {0, 0, -32};
    w.grounded=1;
    w.heading = 90;
    powers(w,w, {24576, 24576}, e);
    madi::EXPECT!(e.action_sound==3527 && e.brake_sound && w.velocity.z==-16 && w.velocity.x>9);
    w = {};
    w.speed = 30;
    e = {};
    powers(w,w, {16384, 16384}, e);
    madi::EXPECT!(w.used==1 && w.boosted && e.action_sound==3527 && !w.velocity.x && !w.velocity.y);
    w = {};
    w.used = 11;
    w.delay = 2;
    e = {};
    powers(w,w, {16384, 16384}, e);
    madi::EXPECT!(!w.boosted && !e.action_sound && w.used==10);
    powers(w,w, {16384}, e);
    madi::EXPECT!(w.boosted && e.action_sound==3527 && w.used==11);
    w = {};
    w.velocity = {.01f, .0101f, -3};
    w.grounded=1;
    powers(w,w, {8192}, e);
    madi::EXPECT!(w.velocity.x==.01f && !w.velocity.y && w.velocity.z==-3);
}
[[=madi::Suite{"stage", "digital overrides and stick navigation thresholds"}]] void digital_axes() {
    mojo::input_packet pad{.axes={170,86,128,128}};
    madi::EXPECT!(!navigation(pad));
    pad.axes = {171,85,128,128};
    madi::EXPECT!(navigation(pad)==(32|16));
    point v{};
    float heading = 0;
    pad.held = 128|64;
    control(v,pad,0,heading);
    madi::EXPECT!(v.x<0 && v.y<0 && std::abs(heading-225)<.01f);
    v = {};
    pad.held = 32;
    pad.axes = {0,128,128,128};
    control(v,pad,0,heading);
    madi::EXPECT!(std::abs(v.x-(1.f-dead)*.35f)<.000001f && v.y==0);
}
[[=madi::Suite{"stage", "wall and floor impacts start sparks and block impacts do not"}]] void impact_sparks() {
    World w{};
    w.velocity = {20, 0, 0};
    TickEvents e{};
    respond(w,w, {{}, {-1, 0, 0}, 0, 26}, e);
    madi::EXPECT!(e.impact && e.impact_sound==3501);
    w = {};
    w.velocity = {0, 20, -20};
    e = {};
    respond(w,w, {{}, {0, 0, 1}, 0, 27}, e, true);
    madi::EXPECT!(e.impact && e.impact_sound==3501);
    w = {};
    w.velocity = {10, 0, 0};
    e = {};
    respond(w,w, {{}, {-1, 0, 0}, 0, 4}, e);
    madi::EXPECT!(!e.impact && e.impact_sound==3501 && std::abs(w.speed-6.f)<.00001f);
}
[[=madi::Suite{"stage", "each ApplyBrake call above the speed floor emits one spark"}]] void brake_sparks() {
    World w{};
    w.grounded=1;
    w.position = {10, 20, 30};
    w.velocity = {5, 0, 0};
    w.speed = 5;
    w.heading = 90;
    TickEvents e{};
    powers(w,w, {8192, 8192}, e);
    madi::EXPECT!(e.brake_sparks==2 && e.brake_center.z==30 && e.brake_heading==90 && e.brake_speed==5);
    e = {};
    powers(w,w, {8192}, e);
    madi::EXPECT!(e.brake_sparks==1);
    w.speed = .01f;
    e = {};
    powers(w,w, {8192}, e);
    madi::EXPECT!(!e.brake_sparks);
}
[[=madi::Suite{"stage", "impact and brake spark records follow the original parameters"}]] void spark_records() {
    using namespace mojo::effects;
    random_sequence r{};
    sparks fx{};
    fx.hit(r, {1, 2, 3}, 4);
    bool ok = true;
    for (auto &s : fx.impact) {
        // RandomNumber(100, 200) speeds, lifetime 200 * [80, 100] / 100 and gravity 1500.
        float h = std::sqrt(s.e.velocity.x * s.e.velocity.x + s.e.velocity.y * s.e.velocity.y);
        ok &= s.e.active && s.center.z == 3 && s.e.gravity == 1500 && s.e.lifetime >= 160 && s.e.lifetime <= 200;
        ok &= h >= 99.9f && h <= 200.1f && s.e.velocity.z >= -.001f;
    }
    madi::EXPECT!(ok);
    // Heading 90: behind the marble is 90 - 270 = -180, so azimuths 130..230 degrees.
    fx.skid(r, {0, 0, 50}, 90, 2);
    auto &b = fx.brake[0];
    float azimuth = std::atan2(b.e.velocity.y, b.e.velocity.x) * 180 / std::numbers::pi_v<float>;
    madi::EXPECT!(b.e.active && b.center.z == 25 && !fx.brake[1].e.active);
    madi::EXPECT!((azimuth >= 129.f || azimuth <= -129.f) && b.e.velocity.z > 0);
    fx.tick_brake();
    // First brake draw: trail sizes 10 and 9 at alphas 160 and 158.9, then the size-4 head.
    std::vector<std::pair<float, float>> drawn;
    fx.draw_brake(1, [&](point, float size, float a) { drawn.push_back({size, a}); });
    madi::EXPECT!(drawn.size() == 3 && drawn[0].first == 10 && drawn[1].first == 9 && drawn[2].first == 4);
    madi::EXPECT!(drawn[0].second == 160 / 128.f && drawn[1].second == 158 / 128.f);
    for (int i = 0; i < 30; ++i)
        fx.tick_impact(), fx.tick_brake();
    madi::EXPECT!(!fx.impact_size() && !fx.brake_size());
}
[[=madi::Suite{"stage", "independent support history and impact cues"}]] void rebounds() {
    World w{};
    w.position.z = radius + 1;
    w.velocity = {3, 0, -6};
    TickEvents e{};
    e.sound = 3511;
    contact solid{{}, {0, 0, 1}, 0, 4};
    respond(w,w, solid, e, true);
    madi::EXPECT!(w.block_top && w.grounded && e.impact_sound==3501 && e.sound==3511);
    // The general case of HandleBallCollisionResponse caches the outgoing horizontal speed.
    madi::EXPECT!(std::abs(w.velocity.z-3.6f)<.00001f && std::abs(w.speed-1.8f)<.00001f && !e.impact);
    w.velocity = {3, 0, -6};
    e = {};
    respond(w,w, solid, e);
    madi::EXPECT!(w.block_top && !w.grounded && !e.impact_sound);
    madi::EXPECT!(std::abs(w.velocity.z-5.1f)<.00001f && std::abs(w.speed-2.98f)<.00001f);
    respond(w,w, {}, e);
    madi::EXPECT!(!w.block_top && !w.grounded);
    contact ground{{}, {0,0,1}, 0, 27};
    w.velocity = {0,0,-15};
    respond(w,w,ground,e);
    madi::EXPECT!(w.grounded && !w.speed && e.impact_sound==3501);
    e = {};
    w.velocity = {0,0,-15};
    respond(w,w,ground,e);
    madi::EXPECT!(!e.impact_sound);
    // The angle exceeds one radian before vertical damping only.
    w.grounded = 0;
    w.velocity = {25, 0, -15};
    respond(w,w, ground, e);
    madi::EXPECT!(e.impact_sound==3501);
    e = {};
    contact wall{{}, {-1,0,0}, 0, 26};
    w.velocity = {7,0,0};
    respond(w,w,wall,e);
    madi::EXPECT!(!e.impact_sound);
    w.velocity = {8,0,0};
    respond(w,w,wall,e);
    madi::EXPECT!(e.impact_sound==3501 && w.velocity.x==-4);
}
[[=madi::Suite{"stage", "roll uses cached speed outgoing axis and brake"}]] void rotation() {
    marble_state m{};
    m.speed = 10;
    auto before = m;
    roll(m,{1,0,0},true);
    roll(m,{0,0,7},false);
    madi::EXPECT!(m==before);
    roll(m,{1,0,7},false);
    madi::EXPECT!(!m.roll[0] && !m.roll[2] && std::abs(m.roll[1]-.0784591f)<.000001f && std::abs(m.roll[3]-.9969173f)<.000001f);
    roll(m,{0,3,0},false);
    madi::EXPECT!(m.roll[0]<0 && m.roll[1]>0 && m.roll[2]<0);
}
[[=madi::Suite{"stage", "Title control records retain float axes and require a terminal record"}]]
void title_record() {
    std::array<std::byte,96> raw{};
    auto set=[&](unsigned at,auto value) { std::memcpy(raw.data()+at,&value,sizeof(value)); };
    set(4,6u);
    set(8,.61875f);
    set(12,-1.00003f);
    madi::EXPECT!(!title_controls(raw));
    set(48,-1);
    auto frames=title_controls(raw);
    madi::REQUIRE!(frames && frames->size()==1);
    madi::EXPECT!(frames->front().x==.61875f && frames->front().held==24576);
    madi::EXPECT!(!title_controls(std::span(raw).first(95)));
    set(8,std::numeric_limits<float>::infinity());
    madi::EXPECT!(!title_controls(raw));
}
[[=madi::Suite{"stage", "Death cells consume Kill Enemy but never Shield or a Prime upgrade"}]]
void death_cell() {
    StageLayout l{};
    l.elements = {{{},6}};
    l.death_cost = 70;
    World w{};
    TickEvents e{};
    w.active=effect::shield;
    pickup(w,w,l,0,e);
    madi::EXPECT!(e.shatter && !w.broken.test(0) && w.energy.spent==70000);
    w = {};
    e = {};
    w.active=effect::killer;
    pickup(w,w,l,0,e);
    madi::EXPECT!(!e.shatter && w.broken.test(0) && e.action_sound==3503 && w.active==effect::none);
    w = {};
    w.selected=3;
    w.mods.bonus=0x1000;
    w.active=effect::spectrum;
    pickup(w,w,l,0,e);
    madi::EXPECT!(w.broken.test(0) && w.active==effect::spectrum && w.has(0x1000));
}
[[=madi::Suite{"stage", "Ending unlock, four Golf turns, eighteen holes and final standings"}]]
void golf_route() {
    using namespace mojo::campaign;
    board b{};
    b.stages.resize(boards);
    madi::EXPECT!(!valid(11,1) && playable(11,18) && !playable(11,19));
    auto w=start(b,count-1);
    w.flow=phase::game_complete;
    TickEvents e{};
    constexpr unsigned cross=16384;
    for (unsigned i=0;i<340;++i) step(w,b,{cross,cross},e);
    madi::REQUIRE!(w.unlocked && w.flow==phase::title && !w.selection);
    for (unsigned i=0;i<40;++i) step(w,b,{cross,cross},e);
    madi::REQUIRE!(w.flow==phase::title && !w.mods.elapsed);
    step(w,b,{128,128},e);
    step(w,b,{cross,cross},e);
    madi::REQUIRE!(w.flow==phase::golf_setup);
    step(w,b,{128,128},e);
    step(w,b,{cross,cross},e);
    madi::REQUIRE!(w.goal.stage==count && w.golf.players==4);
    for (unsigned i=0;i<holes;++i) {
        madi::REQUIRE!(w.goal.stage==count+i);
        if (i==9) {
            madi::REQUIRE!(w.flow==phase::golf_card);
            step(w,b,{cross,cross},e);
        }
        for (unsigned n=0;n<4;++n) {
            auto p=w.golf.player;
            madi::REQUIRE!(!w.golf.scores[i][p]);
            w.golf.strokes[p] = i==17 ? 4-p : p+1;
            w.golf.scores[i][p] = static_cast<unsigned char>(w.golf.strokes[p]);
            golf_turn(w,b,e);
        }
    }
    madi::EXPECT!(w.flow==phase::golf_finish && w.golf.player==0 && w.golf.total(0)==21);
    madi::EXPECT!(golf_award_tier(w.golf,0)==3 && golf_award_tier(w.golf,1)==2 && !golf_award_tier(w.golf,2));
    step(w,b,{cross,cross},e);
    madi::EXPECT!(w.flow==phase::golf_finish && w.golf_award==3 && w.selection==1);
    step(w,b,{cross,cross},e);
    madi::EXPECT!(w.flow==phase::title && w.unlocked && !w.selection && w.mods.bonus==0x1ff0);
    madi::EXPECT!(golf_tier(29)==3 && golf_tier(30)==2 && golf_tier(39)==2 && !golf_tier(40));
    madi::EXPECT!(golf_balls(2)==(0x30u|0x180u|0xc00u));
    w=start(b,boards-1);
    w.golf.scores[17][0]=1;
    golf_turn(w,b,e);
    madi::EXPECT!(w.flow==phase::golf_finish && !w.golf_award && !golf_award_tier(w.golf,0));
}
[[=madi::Suite{"stage", "Golf equal mass impact, restitution and sound latch"}]]
void golf_bump() {
    golf_round g{};
    TickEvents e{};
    g.positions[1].x=2*radius-4;
    g.velocities[0].x=8;
    golf_pair(g,0,1,e);
    madi::EXPECT!(std::abs(g.velocities[0].x-2)<.001f && std::abs(g.velocities[1].x-6)<.001f);
    madi::EXPECT!(e.impact_sound==3543 && g.cooldown[1]==21);
    e={};
    golf_pair(g,0,1,e);
    madi::EXPECT!(!e.impact_sound);
}
[[=madi::Suite{"stage","Golf charge cancellation and scorecard preserve the original swing curve"}]]
void golf_controls() {
    using namespace mojo::campaign;
    board b{};b.stages.resize(boards);
    auto w=start(b,count);
    w.position.z=200;
    w.golf.placed=1;
    TickEvents e{};
    for(unsigned i=0;i<6;++i) step(w,b,{.axes={128,255,128,128}},e);
    madi::REQUIRE!(std::abs(w.golf.power-.5f)<.0001f && !w.golf.moving);
    auto shot=w;
    step(shot,b,{.axes={128,0,128,128}},e);
    madi::EXPECT!(shot.golf.moving && !shot.golf.power && !shot.golf.meter);
    step(w,b,{.pressed=8,.cancel_swing=1},e);
    madi::EXPECT!(w.golf.paused && !w.golf.power && !w.golf.meter && !w.golf.moving);
    step(w,b,{.pressed=8|4096},e);
    madi::EXPECT!(w.flow==phase::golf_card && !w.golf.page);
    step(w,b,{.pressed=32},e);
    madi::EXPECT!(w.golf.page);
    step(w,b,{.pressed=4096},e);
    madi::EXPECT!(w.flow==phase::playing && !w.golf.moving);
}
[[=madi::Suite{"stage", "Golf fall penalties, pickup and replay use bounded storage"}]]
void golf_replay() {
    using namespace mojo::campaign;
    board b{};
    b.stages.resize(boards);
    auto w=start(b,count);
    w.golf.moving=w.golf.placed=1;
    w.golf.strokes[0]=8;
    w.position.z=-601;
    TickEvents e{},f{};
    step(w,b,{},e);
    madi::REQUIRE!(w.golf.strokes[0]==10 && w.golf.scores[0][0]==10 && e.sound==3514);
    auto copy=w;
    bool equal=true;
    auto audit=madi::bench::count([&] {
        for (unsigned i=0;i<10000;++i) {
            step(w,b,{},e);
            step(copy,b,{},f);
            equal &= w==copy && e==f;
        }
    });
    madi::REQUIRE!(audit && audit->allocations_tracked);
    madi::EXPECT!(equal && !audit->allocations && w.goal.stage==count+1);
}
CollisionGeometry floor_mesh() {
    face f{};
    f.radius_squared = 10000;
    f.normal = {0, 0, 1};
    f.corners[0] = {-40, -40, 0};
    f.corners[1] = {40, -40, 0};
    f.corners[2] = {0, 40, 0};
    std::ranges::copy(f.corners, f.original);
    return {{}, 10000, {f}};
}
CollisionGeometry barrier_mesh() {
    auto mesh = floor_mesh();
    auto &face = mesh.faces[0];
    face.normal = {0, 1, 0};
    for (auto &p : face.corners) std::swap(p.y, p.z);
    std::ranges::copy(face.corners, face.original);
    return mesh;
}
CollisionGeometry wide_floor(float z = -25.f) {
    face f{};
    f.center = {0.f, 0.f, z};
    f.radius_squared = 1e9f;
    f.normal = {0, 0, 1};
    f.distance = -z;
    f.corners[0] = {-20000, -20000, z};
    f.corners[1] = {20000, -20000, z};
    f.corners[2] = {0, 20000, z};
    std::ranges::copy(f.corners, f.original);
    return {{0.f, 0.f, z}, 1e9f, {f}};
}
[[=madi::Suite{"coop","three marbles phase only until separated, then exchange normal momentum"}]]
void spawn_contact() {
    board b{};
    party<3> team{};team.level=&b;
    auto w=start(b);w.used=w.entry_turbo=5;w.selected=1;
    team.begin(w,7);
    madi::EXPECT!(team.view(0).selected==1 && !team.view(1).selected && team.view(1).used==5);
    team.collide(0,1);
    madi::EXPECT!(team.view(1).position==point{} && team.ghost[0]==6);
    w.position.x=60;team.balls[1].save(w);team.collide(0,1);
    madi::EXPECT!(team.ghost[0]==4 && team.ghost[1]==4);
    w.velocity={-4,1,0};w.position.x=30;team.balls[1].save(w);
    team.collide(0,1);
    auto a=team.view(0),c=team.view(1);
    madi::EXPECT!(a.velocity.x==-3 && c.velocity.x==-1 && c.velocity.y==1);
    madi::EXPECT!(c.position.x-a.position.x>=2*radius-.0001f);
}
[[=madi::Suite{"coop","pair separation respects blocks, barriers and locks without consuming objects"}]]
void pair_solids() {
    board b{};
    b.block=b.wall=wide_floor(0);
    for(unsigned kind:{2u,14u,16u,17u,7u}) {
        b.stages[0].layout.elements={{{},kind}};
        for(bool removed:{false,true}) {
            party<2> team{};team.level=&b;
            auto w=start(b);w.position.z=radius;
            if(removed) w.broken.set(0);
            team.begin(w,3);team.ghost={};
            w.position.z+=radius;team.balls[1].save(w);
            team.collide(0,1);
            auto low=team.view(0),high=team.view(1);
            bool solid=!removed && (kind==2 || kind==14 || kind==16);
            madi::EXPECT!(std::abs(low.position.z-(solid?radius:.5f*radius))<.001f);
            madi::EXPECT!(high.position.z-low.position.z>=2*radius-.001f);
            madi::EXPECT!(low.broken.test(0)==removed && team.events[0]==TickEvents{});
        }
    }
}
[[=madi::Suite{"coop","swept pairs stop fast crossings and allow glancing misses"}]]
void swept_pair() {
    board b{};
    for(float y:{0.f,10.f,25.f}) {
        party<2> team{};team.level=&b;
        auto v=start(b);
        v.active=effect::shrink;
        v.position={12,y,0};v.velocity={50,0,0};
        team.begin(v,3);team.ghost={};
        v.position={-12,0,0};v.velocity={-50,0,0};
        team.balls[1].save(v);
        team.collide(0,1,{-26,y,0});
        auto a=team.view(0),c=team.view(1);
        madi::EXPECT!((team.events[0].pair_hits==2)==(y<25));
        if(y==0) madi::EXPECT!(a.position.x<c.position.x && a.velocity.x==-25 && c.velocity.x==25);
        if(y==25) madi::EXPECT!(a.position.x==12 && c.position.x==-12);
    }
}
[[=madi::Suite{"coop","shared drain, individual death, double death and bonus elimination"}]]
void team_health() {
    board b{};b.stages[0].ground_contacts=wide_floor(0);
    b.stages[0].layout.death_cost=60;
    auto w=start(b);w.active=effect::drain;w.position.z=radius;
    party<2> t{};t.level=&b;t.begin(w,3);
    std::array<mojo::input_packet,2> p{};
    t.advance(p);
    madi::EXPECT!(t.world.energy.spent==2*increment && t.world.ms==increment);
    w.position.z=-700;
    for(auto &ball:t.balls) ball.save(w);
    t.advance(p);
    madi::EXPECT!(t.world.energy.spent==120000+4*increment && t.world.flow==phase::playing);
    for(unsigned i=0;i<60;++i) t.advance(p);
    madi::EXPECT!(!t.view(0).respawn && !t.view(1).respawn);
    t.world.energy.spent=t.world.energy.limit-1;t.advance(p);
    madi::EXPECT!(t.world.flow==phase::game_over);
    w.goal.is_bonus=1;w.ms=1000;t.begin(w,3);
    w.position.z=radius;t.balls[1].save(w);
    t.advance(p);
    madi::EXPECT!(t.out==1 && t.world.flow==phase::playing && t.world.ms==983);
    w.position.z=-700;t.balls[1].save(w);t.advance(p);
    madi::EXPECT!(t.out==3 && t.world.flow==phase::complete && !t.world.goal.bonus_cleared);
}
[[=madi::Suite{"coop","simultaneous pickup and last block resolve once in slot order"}]]
void team_contacts() {
    board b{};
    b.block = floor_mesh();
    b.wall = floor_mesh();
    auto &layout = b.stages[0].layout;
    layout.initial = {0, 0, 19};
    layout.elements = {{{0, 0, 10}, 37}};
    party<2> team{};
    team.level = &b;
    std::array<mojo::input_packet, 2> pads{};
    team.begin(start(b), 3);
    team.advance(pads);
    madi::REQUIRE!(team.world.broken.test(0) && team.view(0).active == effect::shield);
    madi::EXPECT!(team.view(1).active == effect::none && !team.events[1].action_sound);

    layout.elements = {{{}, 1}};
    team.begin(start(b), 3);
    team.advance(pads);
    madi::REQUIRE!(team.events[0].destroyed == 1 && !team.events[1].destroyed);
    for (unsigned i = 1; i < dispose_frame(red); ++i)
        team.advance(pads);
    madi::EXPECT!(team.events[0].cleared && !team.events[1].cleared && !team.world.goal.left());
    madi::EXPECT!(team.world.flow == phase::complete && team.world.ms == increment * dispose_frame(red));
}
[[=madi::Suite{"coop","personal menus spend a shared infuser only once and guest cannot pause"}]]
void team_choices() {
    board b{};party<2> t{};t.level=&b;
    auto w=start(b);w.result.bonus=bonus_bit_for(yellow);t.begin(w,3);
    std::array<mojo::input_packet,2> p{};
    p[1].released=8;t.advance(p);
    madi::EXPECT!(t.world.flow==phase::playing);
    p[0]=p[1]={1,1};t.advance(p);
    madi::EXPECT!(t.world.flow==phase::playing);
    std::array<decision,2> d{};d.fill({t.generation,action::infuse,yellow});
    p={};t.advance(p,{},d);
    madi::EXPECT!(t.view(0).effective_color()==yellow && !t.world.result.bonus);
    madi::EXPECT!(t.view(1).effective_color()==red && t.world.ms==increment*3);
    madi::EXPECT!(!cooperative::valid_input({1u<<16}));
    madi::EXPECT!(!cooperative::valid_input({.direct=13}));
    madi::EXPECT!(!cooperative::valid_input({.look_x=3600001}));
    madi::EXPECT!(cooperative::valid_input({0,16384,16384}));
}
[[=madi::Suite{"coop","two production predictors recover from stalls and impaired snapshots"}]]
void paired_clients() {
    using G=mojo::online::game;
    using H=sunna::host<sunna::bus_endpoint>;
    using rpc=mojo::online::binding<H>;
    mojo::online::admission room{};room.closed=true;
    using layout=sunna::replicated_layout<G::state>;
    board b{};
    b.stages[0].ground_contacts=wide_floor(0);
    auto v=start(b);v.position.z=radius;
    v.flow=phase::help;
    G::state seed{};seed.level=&b;seed.begin(v,3);
    auto cfg=mojo::online::settings;
    auto config=sunna::host_config_for<G>(cfg,{.max_peers=4});
    madi::REQUIRE!(config);
    sunna::memory_bus bus({.seed=111,.link={.loss_ppm=50000,.latency=sunna::usec{12000},
        .jitter=sunna::usec{3000},.reorder_ppm=20000,.duplicate_ppm=10000}});
    auto h=H::open(*bus.attach(),*config),one=H::open(*bus.attach(),*config),two=H::open(*bus.attach(),*config);
    madi::REQUIRE!(h && one && two);
    auto server=sunna::server_session<G,H>::open(*h,cfg,seed);
    auto id1=one->connect(h->endpoint().local_address(),bus.now());
    auto id2=two->connect(h->endpoint().local_address(),bus.now());
    madi::REQUIRE!(server && id1 && id2);
    auto first=sunna::client_session<G,H>::open(*one,*id1,cfg,seed);
    auto second=sunna::client_session<G,H>::open(*two,*id2,cfg,seed);
    madi::REQUIRE!(first && second);
    bool ok=true,sent=false;
    unsigned slots=0,checks[2]{};
    std::array<std::byte,layout::bytes> bytes{};
    auto audit=madi::bench::count([&] {
        for(unsigned i=0;i<12000 && ok;++i) {
            room.stage(*server);
            server->update(bus.now(),[&](const auto &e) noexcept {
                if constexpr(std::same_as<std::remove_cvref_t<decltype(e)>,sunna::host_event>)
                    if(auto c=std::get_if<sunna::connected_event>(&e)) {
                        room.peers[slots]=c->peer;
                        ok &= bool(server->admit(c->peer,slots++));
                    } else if(auto m=std::get_if<sunna::message_event>(&e)) {
                        (void)rpc::dispatch(room,m->peer,m->channel,m->bytes);
                        room.stage(*server);
                    }
            });
            for(auto client:{&*first,&*second}) {
                if(client==&*second && i>=3000 && i<3200) continue;
                client->update_with_inputs(bus.now(),[](const auto &) noexcept {},[&](sunna::tick t) noexcept {
                    G::input in{};in.generation=1;
                    in.pad=mojo::online::resolve({.axes={128,0,128,128}},float((t*7+client->slot()*90)%360),true);
                    if(t>=100 && t<120 && !client->slot()) in.pad={};
                    return in;
                });
                if(!client->ready()) continue;
                if(!sent && client->slot()==1 && i>100) {
                    bool one_is_guest=client==&*first;
                    rpc tx(one_is_guest?*one:*two);
                    sent=bool(tx.send_decide(one_is_guest?*id1:*id2,decision{1,action::help}));
                }
                G::state image{};
                auto tick=client->copy_confirmed(image);
                if(!tick) {ok=false;break;}
                layout::save(image,bytes);
                ok &= server->hash_at(*tick)==hoshino::state_hash128(bytes);
                auto end=client->current_tick();
                ok &= end-*tick<=cfg.prediction_window;
                for(auto t=*tick+1;t<=end;++t) ok &= client->copy_prediction(t,image);
                // Compare the complete replicated image, excluding local camera filters.
                std::array<std::byte,layout::bytes> predicted{}, current{};
                layout::save(image,predicted);
                layout::save(client->current(),current);
                ok &= predicted==current;
                if(i>4000 && server->current_tick()-*tick<12) ++checks[client->slot()];
            }
            bus.advance(sunna::usec{1000});
        }
    });
    madi::EXPECT!(sent && std::as_const(*server).state().world.flow==phase::playing);
    madi::EXPECT!(audit && !audit->allocations && ok && slots==2 && checks[0]>7000 && checks[1]>7000);
}
[[=madi::Suite{"coop","authority, impaired client and replay agree for 36000 ticks twice"}]]
void network_soak() {
    using G=cooperative;
    using H=sunna::host<sunna::bus_endpoint>;
    using L=sunna::replicated_layout<G::state>;
    constexpr sunna::session_config cfg{.max_players=2,.history=128,.cadence={60,1},.prediction_window=8};
    auto settings=sunna::host_config_for<G>(cfg,{.max_peers=2});
    madi::REQUIRE!(settings);
    board b{};b.stages[0].ground_contacts=wide_floor(0);
    auto world=start(b);world.energy.limit=2'000'000;world.position.z=radius;
    std::array<std::byte,L::bytes> bytes{},reference{};
    for(unsigned pass=0;pass<2;++pass) {
        sunna::memory_bus bus({.seed=42,.link={.loss_ppm=50000,.burst_enter_ppm=3000,.burst_exit_ppm=400000,
            .latency=sunna::usec{40000},.jitter=sunna::usec{3000},.reorder_ppm=10000,.duplicate_ppm=5000}});
        auto h=H::open(*bus.attach(),*settings),peer=H::open(*bus.attach(),*settings);
        madi::REQUIRE!(h && peer);
        G::state replay{};replay.level=&b;replay.begin(world,3);
        auto server=sunna::server_session<G,H>::open(*h,cfg,replay);
        auto id=peer->connect(h->endpoint().local_address(),bus.now());
        madi::REQUIRE!(id && server && server->attach_local_player());
        auto client=sunna::client_session<G,H>::open(*peer,*id,cfg,replay);
        madi::REQUIRE!(client);
        auto ignore=[](const auto &) noexcept {};
        unsigned checks=0;
        bool ok=true;
        auto audit=madi::bench::count([&] {
            for(unsigned i=0;i<120010 && server->current_tick()<36000 && ok;++i) {
                if(server->update(bus.now(),ignore)) {
                    auto tick=server->current_tick();
                    auto applied=server->inputs_at(tick);
                    if(!applied) {ok=false;break;}
                    G::step(replay,*applied,tick);
                    L::save(replay,bytes);
                    ok &= server->hash_at(tick)==hoshino::state_hash128(bytes);
                }
                client->update_with_inputs(bus.now(),ignore,[](sunna::tick t) noexcept {
                    mojo::input_packet p{};
                    p.axes[0]=(t/36)%2?255:0;
                    return p;
                });
                G::state confirmed{};
                if(auto t=client->copy_confirmed(confirmed)) {
                    L::save(confirmed,bytes);
                    ok &= server->hash_at(*t)==hoshino::state_hash128(bytes);
                    ++checks;
                }
                bus.advance(sunna::usec{5000});
            }
        });
        madi::REQUIRE!(audit && audit->allocations_tracked && !audit->allocations);
        madi::EXPECT!(ok && checks>36000 && server->current_tick()==36000 && client->stats().resimulated_ticks);
        L::save(replay,bytes);
        if(!pass) reference=bytes;
        else madi::EXPECT!(reference==bytes);
    }
}
// Every shot on an empty course leaves the map. Each golfer places, charges
// and swings on a fixed cycle; a penalty settles the shot within the cycle.
mojo::input_packet golf_script(unsigned slot,unsigned t) noexcept {
    mojo::input_packet p{};
    unsigned phase=(t+slot*17)%48;
    if(!phase) p.held=p.pressed=16384;
    else if(phase<8) p.axes[1]=255;
    else if(phase==8) p.axes[1]=0;
    return p;
}
[[=madi::Suite{"coop","online Golf alternates eighteen holes, replays a rollback and finishes after a departure"}]]
void online_golf_round() {
    using G=mojo::online::game;
    using L=sunna::replicated_layout<G::state>;
    using namespace mojo::campaign;
    board b{};b.stages.resize(boards);
    auto first=start(b,count);first.flow=phase::playing;first.golf.players=2;
    // rival: out-of-turn input swings and opens the scorecard on every tick.
    auto play=[&](G::state &s,unsigned from,unsigned until,bool rival,auto &&stop) {
        std::array<G::input,2> in{};
        unsigned t=from;
        for(;t<until && !stop(s);++t) {
            auto w=s.world;
            for(unsigned i=0;i<2;++i) {
                auto pad=golf_script(i,t);
                if(rival && w.flow==phase::playing && i!=w.golf.player)
                    pad={.held=4096|32,.pressed=4096|32,.axes={128,0,128,128}};
                in[i]={mojo::online::resolve_golf(pad,float(i*90),true),s.generation};
            }
            G::step(s,in,t);
        }
        return t;
    };
    auto finished=[](const G::state &s) {return s.world.flow==phase::golf_finish;};
    G::state round{};round.level=&b;round.begin(first,3);
    G::state checkpoint{};
    std::array<unsigned,holes> turns{};
    unsigned last_player=0,last_stage=count;
    auto t=play(round,1,40000,false,[&](const G::state &s) {
        auto w=s.world;
        if(s.generation && w.goal.stage==count+5 && !checkpoint.level) checkpoint=s;
        if(golf(w.goal.stage) && (w.golf.player!=last_player || w.goal.stage!=last_stage)) {
            ++turns[w.goal.stage-count];
            last_player=w.golf.player;last_stage=w.goal.stage;
        }
        return w.flow==phase::golf_finish;
    });
    auto w=round.world;
    madi::REQUIRE!(w.flow==phase::golf_finish && checkpoint.level);
    for(unsigned h=0;h<holes;++h) {
        // UpdateGolfLogic passes the turn after every settled stroke: five
        // two-stroke penalties each. The finish then selects the leader.
        madi::EXPECT!(w.golf.scores[h][0]==10 && w.golf.scores[h][1]==10 && turns[h]==(h?10u:9u)+(h==holes-1));
    }
    madi::EXPECT!(!mojo::sim::golf_award_tier(w.golf,0) && !mojo::sim::golf_award_tier(w.golf,1));
    std::array<std::byte,L::bytes> reference{},bytes{};
    L::save(round,reference);
    // Out-of-turn shots and scorecard presses change nothing.
    G::state rivals{};rivals.level=&b;rivals.begin(first,3);
    madi::EXPECT!(play(rivals,1,40000,true,finished)==t);
    L::save(rivals,bytes);
    madi::EXPECT!(hoshino::state_hash128(bytes)==hoshino::state_hash128(reference));
    // Restoring the mid-round image and replaying its inputs reproduces the result.
    auto resumed=checkpoint;
    auto at=resumed.world.tick;
    madi::EXPECT!(play(resumed,at+1,40000,false,finished)==t);
    L::save(resumed,bytes);
    madi::EXPECT!(bytes==reference);

    // The guest leaves while their shot is in the air. It settles, then the
    // host plays the remaining turns alone.
    G::state left{};left.level=&b;left.begin(first,3);
    t=play(left,1,40000,false,[](const G::state &s) {
        auto w=s.world;
        return w.goal.stage==count+2 && w.golf.player==1 && w.golf.moving;
    });
    auto before=left.world.golf;
    madi::REQUIRE!(before.moving && before.player==1);
    left.active=1;
    t=play(left,t,t+200,false,[](const G::state &s) {return !s.world.golf.moving;});
    auto settled=left.world.golf;
    madi::EXPECT!(settled.strokes[1]==before.strokes[1]+2);
    play(left,t,40000,false,finished);
    w=left.world;
    madi::REQUIRE!(w.flow==phase::golf_finish && w.golf.players==1 && w.golf.player==0);
    for(unsigned h=0;h<holes;++h) {
        madi::EXPECT!(w.golf.scores[h][0]==10);
        if(h<2) madi::EXPECT!(w.golf.scores[h][1]==10);
        if(h>2) madi::EXPECT!(!w.golf.scores[h][1]);
    }
}
[[=madi::Suite{"coop","two production Golf clients agree with the authority under impairment"}]]
void online_golf_clients() {
    using G=mojo::online::game;
    using H=sunna::host<sunna::bus_endpoint>;
    using rpc=mojo::online::binding<H>;
    using layout=sunna::replicated_layout<G::state>;
    using namespace mojo::campaign;
    mojo::online::admission room{};room.closed=true;
    board b{};b.stages.resize(boards);
    auto v=start(b,count);v.flow=phase::playing;v.golf.players=2;
    G::state seed{};seed.level=&b;seed.begin(v,3);
    auto cfg=mojo::online::settings;
    auto config=sunna::host_config_for<G>(cfg,{.max_peers=4});
    madi::REQUIRE!(config);
    sunna::memory_bus bus({.seed=211,.link={.loss_ppm=50000,.latency=sunna::usec{12000},
        .jitter=sunna::usec{3000},.reorder_ppm=20000,.duplicate_ppm=10000}});
    auto h=H::open(*bus.attach(),*config),one=H::open(*bus.attach(),*config),two=H::open(*bus.attach(),*config);
    madi::REQUIRE!(h && one && two);
    auto server=sunna::server_session<G,H>::open(*h,cfg,seed);
    auto id1=one->connect(h->endpoint().local_address(),bus.now());
    auto id2=two->connect(h->endpoint().local_address(),bus.now());
    madi::REQUIRE!(server && id1 && id2);
    auto first=sunna::client_session<G,H>::open(*one,*id1,cfg,seed);
    auto second=sunna::client_session<G,H>::open(*two,*id2,cfg,seed);
    madi::REQUIRE!(first && second);
    bool ok=true;
    unsigned slots=0,checks[2]{};
    std::array<std::byte,layout::bytes> bytes{};
    auto audit=madi::bench::count([&] {
        for(unsigned i=0;i<16000 && ok;++i) {
            room.stage(*server);
            server->update(bus.now(),[&](const auto &e) noexcept {
                if constexpr(std::same_as<std::remove_cvref_t<decltype(e)>,sunna::host_event>)
                    if(auto c=std::get_if<sunna::connected_event>(&e)) {
                        room.peers[slots]=c->peer;
                        ok &= bool(server->admit(c->peer,slots++));
                    } else if(auto m=std::get_if<sunna::message_event>(&e)) {
                        (void)rpc::dispatch(room,m->peer,m->channel,m->bytes);
                        room.stage(*server);
                    }
            });
            for(auto client:{&*first,&*second}) {
                if(client==&*second && i>=6000 && i<6200) continue;
                client->update_with_inputs(bus.now(),[](const auto &) noexcept {},[&](sunna::tick t) noexcept {
                    auto slot=client->slot();
                    return G::input{mojo::online::resolve_golf(golf_script(slot,t),float(slot*90+t%360),true),1};
                });
                if(!client->ready()) continue;
                G::state image{};
                auto tick=client->copy_confirmed(image);
                if(!tick) {ok=false;break;}
                layout::save(image,bytes);
                ok &= server->hash_at(*tick)==hoshino::state_hash128(bytes);
                auto end=client->current_tick();
                ok &= end-*tick<=cfg.prediction_window;
                for(auto t=*tick+1;t<=end;++t) ok &= client->copy_prediction(t,image);
                // Compare the complete replicated image, excluding local camera filters.
                std::array<std::byte,layout::bytes> predicted{}, current{};
                layout::save(image,predicted);
                layout::save(client->current(),current);
                ok &= predicted==current;
                if(i>8000 && server->current_tick()-*tick<12) ++checks[client->slot()];
            }
            bus.advance(sunna::usec{3000});
        }
    });
    auto w=std::as_const(*server).state().world;
    madi::EXPECT!(golf(w.goal.stage) && (w.goal.stage>count || w.golf.scores[0][0]));
    madi::EXPECT!(audit && !audit->allocations && ok && slots==2 && checks[0]>6000 && checks[1]>6000);
}
[[=madi::Suite{"stage", "power cells emit their disc cues once and survive rollback"}]]
void power_cells() {
    struct cell {
        unsigned kind;
        effect expected;
        unsigned cue;
    };
    constexpr cell cells[]{
        {7, effect::slow, 3536}, {8, effect::wobble, 3537}, {9, effect::drain, 3538},
        {10, effect::reverse, 3539}, {11, effect::shrink, 3540}, {12, effect::magnet, 3541},
        {37, effect::shield, 3534}, {38, effect::spectrum, 3531}, {39, effect::demagnetize, 3532},
        {40, effect::killer, 3533}, {41, effect::turbo, 3527}, {46, effect::steel, 3533}};
    board b{};
    b.wall = floor_mesh();
    auto &stage = b.stages[0];
    stage.ground_contacts = wide_floor(0);
    stage.layout.initial = {0, 0, 19};
    stage.layout.elements = {{{0, 0, 10}, 7}, {{400, 0, 25}, 36}};
    madi::REQUIRE!(stage.layout.link_actors());
    stage.layout.guard_range = 200;
    stage.layout.guard_speed = 10;
    for (auto c : cells) {
        stage.layout.elements[0].kind = c.kind;
        auto w = start(b);
        auto image = std::bit_cast<solo::image>(w);
        TickEvents event{}, again{};
        step(w, b, {}, event);
        madi::REQUIRE!(w.active == c.expected && w.broken.test(0) && event.action_sound == c.cue);
        auto replay = std::bit_cast<World>(image);
        step(replay, b, {}, again);
        madi::EXPECT!(w == replay && event == again);
        bool matched = true;
        auto audit = madi::bench::count([&] {
            for (unsigned tick = 1; tick < 10000; ++tick) {
                step(w, b, {}, event);
                step(replay, b, {}, again);
                matched &= w == replay && event == again && !event.action_sound;
            }
        });
        madi::REQUIRE!(audit && audit->allocations_tracked);
        madi::EXPECT!(matched && !audit->allocations);
        if (c.expected == effect::shrink)
            madi::EXPECT!(w.size <= .6f && w.position.z < 15.f);
    }
}
[[=madi::Suite{"stage", "diode entry, transit and recovery restore from the shrinking frame"}]]
void diode_transit() {
    board b{};
    b.block = barrier_mesh();
    auto &layout = b.stages[0].layout;
    layout.elements = {{{}, 42}};
    layout.initial = {0, -10, 0};
    auto w = start(b);
    TickEvents e{}, again{};
    step(w, b, {}, e);
    madi::REQUIRE!(w.diode_phase == 1 && e.action_sound == 3513);
    auto restored = std::bit_cast<World>(std::bit_cast<solo::image>(w));
    unsigned moved = 0;
    for (unsigned i = 0; i < 20; ++i) {
        step(w, b, {}, e);
        step(restored, b, {}, again);
        madi::EXPECT!(w == restored && e == again && !e.action_sound);
        moved += e.relocated;
    }
    madi::EXPECT!(moved == 1 && w.position.y == 90 && w.size == 1 && !w.diode_phase);
    w = start(b);
    w.position.y = 10;
    step(w, b, {}, e);
    madi::EXPECT!(!w.diode_phase && e.contact == 3);
}
[[=madi::Suite{"stage", "rotated arrow carries the marble along the grid after a stage jump"}]]
void rotated_diode() {
    board b{};
    b.block = barrier_mesh();
    constexpr unsigned index=mojo::campaign::index(9,10);
    b.stages.resize(index+1);
    auto &layout=b.stages[index].layout;
    layout.elements={{{},42,90}};
    layout.initial={-10,0,0};
    auto w=start(b);
    reset_world(w,b,index);
    TickEvents e{};
    step(w,b,{},e);
    madi::REQUIRE!(w.diode_phase==1 && e.action_sound==3513);
    for (unsigned i=0;i<20 && w.diode_phase;++i) step(w,b,{},e);
    madi::EXPECT!(!w.diode_phase && w.size==1 && w.position.x==90 && std::abs(w.position.y)<.001f);
    reset_world(w,b,index);
    w.position.x=10;
    step(w,b,{},e);
    madi::EXPECT!(!w.diode_phase && e.contact==3 && !e.action_sound);
}
[[=madi::Suite{"stage", "rotated reward refunds energy once from the marked side only"}]]
void rotated_award() {
    board b{};
    b.wall = barrier_mesh();
    auto &layout=b.stages[0].layout;
    layout.elements={{{},31,90}};
    layout.ice_addition=100;
    for (float x:{-10.f,10.f}) {
        auto w=start(b);
        w.energy.spent=500;
        w.position.x=x;
        TickEvents e{};
        step(w,b,{},e);
        if (x<0) {
            madi::EXPECT!(!w.broken.test(0) && e.contact==33 && w.energy.spent==500+increment);
        } else {
            madi::REQUIRE!(w.broken.test(0) && !e.contact && e.action_sound==3510);
            step(w,b,{},e);
            madi::EXPECT!(!e.action_sound && w.energy.spent==400+2*increment);
        }
    }
}
[[=madi::Suite{"stage", "Final block disposal takes precedence over diode entry"}]]
void simultaneous_clear() {
    board b{};
    b.block = barrier_mesh();
    auto &layout = b.stages[0].layout;
    layout.elements = {{{}, 1}, {{}, 42}};
    b.stages[0].ground_contacts = floor_mesh();
    layout.initial = {0, -10, 14};
    auto w = start(b);
    w.broken.set(0);
    w.breaking[0] = dispose_frame(red) - 1;
    w.pulse.state[1] = 3;
    w.pulse.scale[1] = 1;
    w.velocity = {1, 0, -1};
    TickEvents e{};
    step(w, b, {}, e);
    madi::EXPECT!(e.cleared && w.flow == phase::complete && !w.diode_phase);
    madi::EXPECT!(e.contact == 27 && w.grounded && std::abs(w.position.z - radius) < .0001f);
    madi::EXPECT!(w.pulse.scale[1] == .95f);
    madi::EXPECT!(w.velocity == point{} && w.origin_z == w.position.z);
}
[[=madi::Suite{"stage", "One-way award refunds energy without bouncing"}]]
void award_response() {
    board b{};
    b.wall = floor_mesh();
    auto &layout = b.stages[0].layout;
    layout.elements = {{{}, 35}};
    layout.initial = {0, 0, 10};
    layout.ice_addition = 100;
    auto w = start(b);
    w.energy.spent = 50;
    TickEvents e{};
    step(w, b, {}, e);
    madi::EXPECT!(w.broken.test(0) && !w.energy.spent && !e.contact && e.action_sound == 3510);
}
[[=madi::Suite{"stage", "World skip exposes the award before opening the next world"}]]
void world_award() {
    board b{};
    auto w = start(b);
    w.flow = phase::world_complete;
    w.mods.award = 1;
    TickEvents e{};
    step(w, b, {16384, 16384}, e);
    madi::EXPECT!(w.flow == phase::world_complete && w.mods.elapsed == 200 && w.mods.award == 1);
    step(w, b, {8, 8}, e);
    madi::EXPECT!(w.flow == phase::opening && !w.mods.award && !w.mods.elapsed);
}
[[=madi::Suite{"stage","missing stage help starts solo and shared play without changing the preference"}]]
void missing_help() {
    board b{};
    b.stages.resize(2);
    b.stages[1].help="Test";
    TickEvents e{};
    for(bool disabled:{false,true}) {
        auto w=start(b);
        w.skip_help=disabled;
        for(unsigned i:{0u,1u,0u}) {
            w.goal.stage=i;
            enter(w,b,true);
            w.flow=phase::approach;
            w.blend=.999f;
            party<2> team{};
            team.level=&b;
            team.begin(w,3);
            std::array<mojo::input_packet,2> pads{};
            team.advance(pads);
            step(w,b,{},e);
            auto expected=i && !disabled ? phase::help : phase::playing;
            madi::EXPECT!(w.flow==expected && team.view(0).flow==expected && team.view(1).flow==expected);
            madi::EXPECT!(w.skip_help==disabled && w.ms==(expected==phase::help?0:increment) && team.world.ms==w.ms);
        }
    }
}
[[=madi::Suite{"stage","Golf only starts the help countdown for enabled messages"}]]
void golf_help() {
    board b{};
    constexpr auto first=mojo::campaign::count;
    b.stages.resize(first+3);
    b.stages[first].help=b.stages[first+2].help="Test";
    for(bool disabled:{false,true}) {
        auto w=start(b);
        w.flow=phase::golf_setup;
        w.skip_help=disabled;
        TickEvents e{};
        step(w,b,{16384,16384},e);
        madi::REQUIRE!(w.goal.stage==first && w.mods.elapsed==(disabled?0:300));
        for(unsigned i=0;i<2;++i) {
            w.golf.scores[i][0]=1;
            golf_turn(w,b,e);
            madi::EXPECT!(w.goal.stage==first+i+1 && w.mods.elapsed==(i && !disabled?300:0));
        }
    }
}
[[=madi::Suite{"coop","online Golf keeps publishing frames across holes and dismisses hole help"}]]
void online_golf_hole_help() {
    using G=mojo::online::game;
    using namespace mojo::campaign;
    board b{};b.stages.resize(boards);
    b.stages[count].help=b.stages[count+1].help="Test";
    auto first=start(b,count);first.flow=phase::playing;first.golf.players=2;
    G::state s{};s.level=&b;s.begin(first,3);
    mojo::online::admission room{};
    room.observe(s,1);
    madi::REQUIRE!(mojo::online::displayable(room.committed,s,1));
    // Finish hole 1 with both golfers' stroke limits, as the round test does.
    unsigned t=1;
    for(;t<20000 && s.world.goal.stage==count;++t) {
        std::array<G::input,2> in{};
        for(unsigned i=0;i<2;++i) in[i]={mojo::online::resolve_golf(golf_script(i,t),0,true),s.generation};
        G::step(s,in,t);
        room.observe(s,t);
    }
    madi::REQUIRE!(s.world.goal.stage==count+1 && s.world.mods.elapsed);
    // The hole changed inside the committed generation; the frame stays displayable.
    madi::EXPECT!(room.committed.stage==count && mojo::online::displayable(room.committed,s,t));
    // Either golfer's accept clears the prompt on the next step.
    std::array<G::input,2> in{};
    in[1]={mojo::online::resolve_golf({.held=16384,.pressed=16384},0,true),s.generation};
    G::step(s,in,t);
    madi::EXPECT!(!s.world.mods.elapsed && s.world.flow==phase::playing);
    // A campaign stage that differs from the commit still waits for its own commit.
    auto campaign=s;campaign.world.goal.stage=1;
    madi::EXPECT!(!mojo::online::displayable({.generation=s.generation,.stage=0,.tick=1},campaign,t));
    madi::EXPECT!(!mojo::online::displayable({.generation=s.generation+1,.stage=count,.tick=1},s,t));
}
[[=madi::Suite{"stage", "world wipe flyby camera help and consumed controls"}]] void entry() {
    board b{};
    b.stages[0].help="Test";
    b.stages[0].layout.initial = {0, 0, 50};
    b.stages[0].layout.flyby = {25, 7, 94};
    b.stages[0].layout.flyby_pitch = 123.5f;
    b.stages[0].layout.flyby_zoom = 1100;
    b.stages[0].layout.flyby_yaw = 37.2f;
    b.stages[0].layout.yaw = 257.1f;
    b.stages[0].ground_contacts = floor_mesh();
    auto w = start(b);
    w.flow = phase::title;
    TickEvents e{};
    step(w, b, {16384, 16384}, e);
    madi::REQUIRE!(w.flow==phase::closing && e.sound==3548);
    for (unsigned i = 0; i < 128 && w.flow != phase::world_hold; ++i)
        step(w, b, {16384}, e);
    madi::REQUIRE!(w.flow==phase::world_hold && !w.ms && !w.used && w.grounded);
    auto waiting = w;
    step(w, b, {0, 0, 16384}, e);
    madi::EXPECT!(w.flow==phase::world_skip);
    for (unsigned i = 0; i < 48 && w.flow != phase::stage_hold; ++i)
        step(w, b, {}, e);
    madi::REQUIRE!(w.flow==phase::stage_hold);
    w = waiting;
    for (unsigned i = 0; i < 180 && w.flow != phase::stage_hold; ++i)
        step(w, b, {}, e);
    madi::REQUIRE!(w.flow==phase::stage_hold && !w.ms);
    for (unsigned i = 0; i < 167; ++i)
        step(w, b, {}, e);
    madi::EXPECT!(w.record_page && !w.ms);
    step(w, b, {16384, 16384}, e);
    madi::REQUIRE!(w.flow==phase::approach && e.sound==3548);
    auto restore = w;
    for (unsigned i = 0; i < 66; ++i)
        step(w, b, {16384}, e);
    madi::EXPECT!(w.flow==phase::approach && !w.ms);
    step(w, b, {}, e);
    madi::REQUIRE!(w.flow==phase::help && !w.ms && w.zoom==605 && w.yaw==257.1f);
    auto expected = w;
    for (unsigned i = 0; i < 67; ++i)
        step(restore, b, {}, e);
    madi::EXPECT!(restore==expected);
    step(w, b, {16384, 16384}, e);
    madi::EXPECT!(w.flow==phase::playing && w.ms==17 && !w.used && !e.action_sound);
    step(expected, b, {0, 0, 8}, e);
    madi::EXPECT!(expected.flow==phase::playing && expected.ms==17);
    auto skip = start(b);
    skip.skip_help = 1;
    enter(skip, b);
    skip.flow = phase::stage_hold;
    step(skip, b, {8, 8}, e);
    for (unsigned i = 0; i < 67; ++i)
        step(skip, b, {}, e);
    madi::EXPECT!(skip.flow==phase::playing && skip.ms==17);
}
[[=madi::Suite{"stage", "collision record bounds and duplicate triples"}]] void faces() {
    blob d(172);
    put(d, 12, 0x461c4000);
    put(d, 16, 1);
    auto mesh = floor_mesh();
    std::memcpy(d.data() + 32, mesh.faces.data(), 140);
    madi::EXPECT!(CollisionGeometry::parse(d));
    put(d, 136, 0);
    madi::EXPECT!(!CollisionGeometry::parse(d));
    put(d, 16, 0xffffffff);
    madi::EXPECT!(!CollisionGeometry::parse(d));
    madi::EXPECT!(!mojo::snapshot::inspect(d,d,d,{}));
}
[[=madi::Suite{"stage", "energy carry and disc meter boundaries"}]] void energy_frames() {
    energy_state gauge{};
    for (unsigned i = 1; i <= 25; ++i) {
        madi::REQUIRE!(!gauge.drain(16799));
        madi::EXPECT!(gauge.frame() == 26 - i);
        madi::EXPECT!(gauge.drain(1) == (i == 25));
        madi::EXPECT!(gauge.frame() == 25 - i);
    }
    madi::EXPECT!(gauge.drain(17) && gauge.spent == 420000);
    for (unsigned elapsed : {3026u, 8619u, 10948u}) {
        gauge.spent = 16898;
        for (unsigned i = 0; i < elapsed; i += 17)
            gauge.drain(17);
        madi::EXPECT!(gauge.spent == 16898 + elapsed && gauge.frame() == 24);
    }
}
[[=madi::Suite{"stage", "energy exhaustion animation restore retry and decline"}]] void exhaustion() {
    board b{};
    b.stages[0].layout.initial = {0, 0, 50};
    b.stages[0].ground_contacts = floor_mesh();
    auto w = start(b);
    TickEvents e{};
    step(w, b, {0,0,8}, e);
    step(w, b, {}, e);
    madi::REQUIRE!(w.flow == phase::paused && !w.energy.spent);
    step(w, b, {0,0,4096}, e);
    auto replay = w;
    auto run = [&] {
        for (unsigned i = 1; i <= 24705; ++i)
            step(w, b, {}, e);
        if (w.flow != phase::playing || w.energy.spent != 419985)
            return false;
        step(w, b, {}, e);
        if (w.flow != phase::game_over || w.energy.frame() || w.energy.spent != 420000)
            return false;
        for (unsigned i = 1; i <= 241; ++i) {
            auto restored = std::bit_cast<World>(std::bit_cast<solo::image>(w));
            TickEvents again{};
            step(w, b, {16384,16384}, e);
            step(restored, b, {16384,16384}, again);
            if (w != restored || again != e || w.flow != (i == 241 ? phase::confirm : phase::game_over))
                return false;
            if (e.shatter != (i == 1) || e.sound != (i == 1 ? 3503u : 0u) || !w.energy.shattered)
                return false;
            if (i == 110 && (w.energy.game_y != 170 || w.energy.over_y != 270 || w.energy.delay != 56))
                return false;
        }
        return w.energy.game_y == -100 && w.energy.over_y == 500 && w.ms == 24947 * 17;
    };
    bool ok = false;
    auto audit = madi::bench::count([&] { ok = run(); });
    madi::REQUIRE!(audit && audit->allocations_tracked && !audit->allocations && ok);
    auto exhausted = w;
    w = replay;
    madi::REQUIRE!(run() && w == exhausted);
    step(w, b, {0,0,4096}, e);
    madi::EXPECT!(w.flow == phase::title && e.sound == 3530 && e.restarted);
    w = exhausted;
    w.energy.entry_spent = 16898;
    w.entry_turbo = 3;
    step(w, b, {0,0,16384}, e);
    madi::EXPECT!(w.flow == phase::retry_close && e.sound == 3548 && !e.restarted);
    for(unsigned i=0;i<41;++i)
        step(w,b,{},e);
    madi::EXPECT!(w.flow == phase::retry_open && e.restarted && !w.ms);
    madi::EXPECT!(w.energy.spent == 16898 && w.used == 3 && !w.energy.delay && !w.energy.shattered);
}
[[=madi::Suite{"stage", "neutral drop ground response and restore 10000 ticks"}]] void drop() {
    board b{};
    b.stages[0].layout.initial = {0, 0, 50};
    b.stages[0].ground_contacts = floor_mesh();
    auto w = start(b);
    TickEvents e{};
    step(w, b, {}, e);
    madi::EXPECT!(w.position.z==49.7f && w.velocity.z==-.6f && w.ms==17 && !e.contact);
    auto advance = [&] {
        for (unsigned i = 0; i < 10000; ++i) {
            auto restored = w;
            TickEvents repeated{};
            step(w, b, {}, e);
            step(restored, b, {}, repeated);
            if (restored != w || e != repeated)
                return false;
        }
        return true;
    };
    bool same = false;
    auto audit = madi::bench::count([&] { same = advance(); });
    madi::REQUIRE!(audit && audit->allocations_tracked);
    madi::EXPECT!(same && audit->allocations==0);
    madi::EXPECT!(w.tick==10001 && w.ms==170017 && w.grounded && e.contact==27);
    madi::EXPECT!(std::abs(w.position.z-radius)<.0001f && std::abs(w.velocity.z-.18378378f)<.0001f);
}
[[=madi::Suite{"stage", "fast marble rebounds on the entry side of a wrong-color cell"}]]
void fast_cell() {
    board b{};
    b.block = barrier_mesh();
    auto &layout = b.stages[0].layout;
    layout.elements = {{{}, 2}};
    for (float side : {-1.f, 1.f}) {
        layout.initial = {0, side * 21.f, 0};
        auto w = start(b);
        w.velocity.y = -side * 50.f;
        TickEvents e{};
        step(w, b, {}, e);
        madi::REQUIRE!(e.contact == 2 && !w.broken.test(0) && e.impact_sound == bump_cue[green]);
        madi::REQUIRE!(side * w.position.y >= radius - .001f && side * w.velocity.y > 0);
        step(w, b, {}, e);
        madi::EXPECT!(side * w.position.y > radius && !e.contact);
        w = start(b);
        w.color = green;
        w.velocity.y = -side * 50.f;
        step(w, b, {}, e);
        madi::EXPECT!(w.broken.test(0) && side * w.position.y < 0);

        // Crossing the plane outside the triangle must not create a phantom wall.
        w = start(b);
        w.position.x = 65.f;
        w.velocity.y = -side * 50.f;
        step(w, b, {}, e);
        madi::EXPECT!(!e.contact && !w.broken.test(0) && side * w.position.y < 0);
    }
}
[[=madi::Suite{"stage", "solid cell face rebounds once across triangle seams"}]]
void cell_seam() {
    board b{};
    auto &layout = b.stages[0].layout;
    layout.elements = {{{}, 2}};
    b.block = barrier_mesh();
    auto f = b.block.faces.front();
    auto triangle = [&](point a, point c, point d) {
        f.corners[0] = a;
        f.corners[1] = c;
        f.corners[2] = d;
        std::ranges::copy(f.corners, f.original);
        return f;
    };
    point a{-25,0,-25}, c{25,0,-25}, d{25,0,25}, h{-25,0,25};
    b.block.faces = {triangle(a,c,d), triangle(a,d,h)};
    for (int order = 0; order < 2; ++order) {
        std::ranges::reverse(b.block.faces);
        for (float x : {-12.f, 12.f}) {
            layout.initial = {x,-26,0};
            auto w = start(b);
            w.velocity.y = 40;
            TickEvents e{};
            step(w,b,{},e);
            madi::EXPECT!(e.contact == 2 && std::abs(w.velocity.x) < .001f && std::abs(w.velocity.y + 24) < .001f);
            for (int i = 0; i < 3; ++i) {
                step(w,b,{},e);
                madi::EXPECT!(!e.contact && w.velocity.y < -23.f);
            }
        }
    }

    // The sphere clips the edge without its center ever entering the square.
    layout.initial = {40,-21,0};
    auto w = start(b);
    w.velocity.y = 50;
    TickEvents e{};
    step(w,b,{},e);
    madi::REQUIRE!(e.contact == 2 && w.velocity.x > 25 && w.velocity.y > 0);
    step(w,b,{},e);
    madi::EXPECT!(!e.contact && w.velocity.x > 25);

    // A shallow overlap while separating is not a second impact.
    layout.initial = {0,-18,0};
    w = start(b);
    w.velocity.y = -1;
    step(w,b,{},e);
    madi::EXPECT!(!e.contact && w.velocity.y == -1 && !e.impact_sound);
}
[[=madi::Suite{"stage", "wrong colors bump with their cue and pulse from the current scale"}]] void wrong_color() {
    static_assert(dispose_frame(red) == 17 && dispose_frame(green) == 17 && dispose_frame(ice) == 8);
    World w{};
    w.velocity = {10, 0, 0};
    TickEvents e{};
    contact c{{}, {-1, 0, 0}, 0, 2};
    c.cue = bump_cue[ice];
    c.block = 3;
    respond(w,w, c, e);
    madi::EXPECT!(e.impact_sound==3523 && w.pulse.state[3]==3 && !e.impact);
    // Slow bumps play nothing and leave the pulse alone.
    w = {};
    w.velocity = {4, 0, 0};
    e = {};
    respond(w,w, c, e);
    madi::EXPECT!(!e.impact_sound && !w.pulse.state[3]);
    // DrawBlockActorModel states 3-5 from rest: 0.95 down to 0.8, 1.95 up, 0.95 back to 1.
    pulses p{};
    p.scale.fill(1);
    p.state[0] = 3;
    float low = 1, high = 1;
    unsigned draws = 0;
    while (p.state[0] && draws < 100) {
        p.advance();
        low = std::min(low, p.scale[0]);
        high = std::max(high, p.scale[0]);
        ++draws;
    }
    madi::EXPECT!(!p.state[0] && p.scale[0]==1 && low<=.8f && low>.75f && high>1.4f && draws<40);
}
[[=madi::Suite{"stage", "ice breaks after the last colored block and refills health"}]] void ice_blocks() {
    board b{};
    b.stages[0].layout.initial = {0, 0, 19};
    b.stages[0].layout.ice_addition = 21000;
    b.stages[0].layout.elements = {{{}, 1}, {{}, 5}};
    b.block = floor_mesh();
    b.wall = floor_mesh();
    auto w = start(b);
    madi::REQUIRE!(w.goal.count[red]==1 && w.goal.count[ice]==1 && !w.goal.final_blocks);
    w.energy.spent = 30000;
    TickEvents e{};
    step(w, b, {}, e);
    madi::EXPECT!(e.destroyed==1 && broken_blocks(e,b.stages[0].layout,red)==1 && !broken_blocks(e,b.stages[0].layout,ice) && w.broken==1 && e.contact==2);
    unsigned final_tick = 0, ice_tick = 0, clear_tick = 0, bumps = 0;
    for (unsigned i = 2; i <= 60 && !clear_tick; ++i) {
        step(w, b, {}, e);
        bumps += e.contact == 2 && !e.destroyed;
        if (e.final_blocks)
            final_tick = i;
        if (e.destroyed == 2)
            ice_tick = i;
        if (e.cleared)
            clear_tick = i;
    }
    madi::EXPECT!(bumps && final_tick==17 && ice_tick>=17 && clear_tick==ice_tick+7 && w.flow==phase::complete);
    madi::EXPECT!(w.energy.spent==30000 + 17 * clear_tick - 21000 && !w.goal.left());
}
[[=madi::Suite{"stage", "a cleared stage opens the next through the stage card"}]] void next_stage() {
    board b{};
    b.stages.resize(2);
    b.stages[0].layout.target = 10;
    b.stages[1].layout.target = 15;
    b.stages[1].layout.pitch = 114.7f;
    b.stages[1].layout.zoom = 550;
    b.stages[1].layout.initial = {5, 6, 70};
    b.stages[1].layout.elements = {{{}, 1}, {{}, 5}, {{50, 0, 0}, 14}};
    auto w = start(b);
    w.flow = phase::complete;
    w.goal.count = {};
    w.ms = 10001;
    w.energy.spent = 12000;
    w.used = 3;
    w.skip_help = 1;
    TickEvents e{};
    unsigned at = 0;
    for (unsigned i = 1; i <= 700 && !at; ++i) {
        step(w, b, {}, e);
        if (e.next_stage)
            at = i;
    }
    madi::REQUIRE!(at==373 && w.goal.stage==1 && w.flow==phase::retry_open);
    madi::EXPECT!(w.energy.spent==12000 && w.energy.entry_spent==12000 && w.used==3 && w.skip_help);
    madi::EXPECT!(w.goal.count[red]==1 && w.goal.count[ice]==1 && w.goal.left()==2 && !w.ms && !w.result.records[0]);
    madi::EXPECT!(w.position==b.stages[1].layout.initial);
    madi::EXPECT!(w.entry_pitch==116 && w.entry_zoom==605);
    auto loaded = w;
    enter(loaded,b,true);
    madi::EXPECT!(loaded.entry_pitch==114.7f && loaded.entry_zoom==550);
    for (unsigned i = 0; i < 60 && w.flow == phase::retry_open; ++i)
        step(w, b, {}, e);
    madi::EXPECT!(w.flow==phase::stage_in);
    // Clearing the last stage requests the successor and stays there.
    w.flow = phase::complete;
    w.goal.count = {};
    for (unsigned i = 0; i < 700 && w.flow == phase::complete; ++i)
        step(w, b, {}, e);
    madi::EXPECT!(w.flow==phase::advance && w.goal.stage==1);
}
[[=madi::Suite{"stage", "dismissing help with the turbo button does not boost"}]] void help_latch() {
    board b{};
    b.stages[0].layout.initial = {0, 0, 400};
    auto w = start(b);
    w.flow = phase::help;
    TickEvents e{};
    step(w, b, {16384, 16384}, e);
    madi::EXPECT!(w.flow==phase::playing && w.boosted && !w.used && !e.action_sound);
    step(w, b, {16384}, e);
    madi::EXPECT!(!w.used && !e.action_sound && !w.trail);
    step(w, b, {0, 0, 16384}, e);
    step(w, b, {16384, 16384}, e);
    madi::EXPECT!(w.used==1 && e.action_sound==3527 && w.trail);
}
[[=madi::Suite{"stage", "block, ice and turbo particles follow their original records"}]] void colored_particles() {
    using namespace mojo::effects;
    explosions fx{};
    fx.spawn({}, false, 2);
    fx.spawn({}, false, 4);
    auto &blue_burst = fx.slots[0], &ice_burst = fx.slots[1];
    bool ok = blue_burst.color == 2 && ice_burst.color == 4;
    for (auto &p : blue_burst.particles)
        ok &= p.gravity == 800 && p.origin == point{};
    for (auto &p : ice_burst.particles) {
        // CreateParticleExplosion offsets X and Y by the radius around the azimuth.
        float h = std::sqrt(p.origin.x * p.origin.x + p.origin.y * p.origin.y);
        ok &= p.gravity == 0 && !p.velocity.x && !p.velocity.y && p.velocity.z >= 0 && std::abs(h - 25) < .01f;
    }
    madi::EXPECT!(ok);
    unsigned drawn = 0;
    fx.draw(1, [&](point, float, float) { ++drawn; }, 4);
    madi::EXPECT!(drawn == 30 * 3);
    random_sequence r{};
    sparks trail{};
    for (unsigned i = 0; i < 7; ++i)
        trail.boost(r, {1, 2, 3}, 90, 10);
    unsigned active = 0;
    for (auto &s : trail.turbo) {
        active += s.e.active;
        ok &= s.e.gravity == 0 && s.e.velocity.z == 0 && s.e.lifetime >= 80 && s.e.lifetime <= 100;
    }
    madi::EXPECT!(ok && active == 5 && !trail.turbo_opacity[0]);
    trail.tick_turbo();
    madi::EXPECT!(trail.turbo_opacity[0] == 1 && trail.turbo[0].e.age == 10);
    for (unsigned i = 0; i < 10; ++i)
        trail.tick_turbo();
    madi::EXPECT!(!trail.turbo_size() && trail.turbo_opacity[0] > 0 && trail.turbo_opacity[0] < .2f);
}
[[=madi::Suite{"stage", "stick threshold block destruction and persistent obstacle"}]] void blocks() {
    board b{};
    b.stages[0].layout.initial = {0, 0, 19};
    b.stages[0].layout.elements.push_back({{}, 1});
    b.block = floor_mesh();
    b.wall = floor_mesh();
    auto w = start(b);
    madi::REQUIRE!(w.goal.count[red]==1 && w.goal.left()==1);
    auto before = w;
    TickEvents e{}, repeated{};
    step(w, b, {}, e);
    madi::EXPECT!(e.destroyed==1 && !e.cleared && broken_blocks(e,b.stages[0].layout,red)==1 && !e.sound && w.goal.count[red]==1 && w.breaking[0]==1);
    step(before, b, {}, repeated);
    madi::EXPECT!(before==w && repeated==e);
    for (unsigned i=2;i<=16;++i) {
        step(w,b,{},e);
        madi::EXPECT!(!e.destroyed && !e.sound && !e.cleared && w.goal.count[red]==1 && w.breaking[0]==i);
    }
    auto restore=w;
    step(w,b,{},e);
    step(restore,b,{},repeated);
    madi::EXPECT!(w==restore && e==repeated && e.cleared && e.final_blocks && !w.goal.left() && !w.breaking[0] && w.flow==phase::complete);
    madi::EXPECT!(w.energy.spent==w.ms);
    step(w,b,{},e);
    madi::EXPECT!(!e.cleared);
    b.stages[0].layout.elements[0].kind = 14;
    w = start(b);
    step(w, b, {}, e);
    madi::EXPECT!(e.contact==4 && !e.destroyed && w.velocity.z>0);
    mojo::input_packet pad{};
    pad.axes[0] = 170;
    point v{};
    control(v, pad, 0, w.heading);
    madi::EXPECT!(v.x==0);
    pad.axes[0] = 171;
    control(v, pad, 0, w.heading);
    madi::EXPECT!(v.x>0);
}

[[=madi::Suite{"stage", "transport lift ranking reward and automatic transition"}]] void finish_sequence() {
    board b{};
    b.stages[0].layout.target = 10;
    auto run=[&](unsigned ms, unsigned end) {
        auto w=start(b);
        w.flow=phase::complete;
        w.goal.count={};
        w.ms=ms;
        w.yaw=358;
        w.position.z=w.origin_z=19;
        for(unsigned i=1;i<=end;++i) {
            auto copy=std::bit_cast<World>(std::bit_cast<solo::image>(w));
            TickEvents e{},repeat{};
            step(w,b,{16384,16384},e);
            step(copy,b,{},repeat);
            copy.prior=w.prior;
            if(w!=copy || e!=repeat || w.ms!=ms || w.energy.spent || e.ranked!=(i==98))
                return false;
            if(e.sound!=((i==98 && ms<=10000)?3564u:0u))
                return false;
            if(i==20 && (w.position.z!=19 || w.result.beam!=1 || w.yaw!=38))
                return false;
            if(i==45 && (w.position.z!=156.5f || w.result.scale<=.1f))
                return false;
            if(i==46 && w.result.scale!=0)
                return false;
            if(i==98 && (w.result.stage_x!=264 || w.result.complete_x!=224 || w.result.rank!=0))
                return false;
            if(w.flow!=(i==end?phase::advance:phase::complete))
                return false;
        }
        return w.result.records[0]==ms && w.result.bonus==unsigned(ms<=10000);
    };
    bool ok=false;
    auto audit=madi::bench::count([&]{ok=run(10000,641) && run(10001,373);});
    madi::REQUIRE!(audit && audit->allocations_tracked && !audit->allocations);
    madi::EXPECT!(ok);
}
[[=madi::Suite{"stage", "best times insertion and award ordering"}]] void rankings() {
    completion r{};
    r.records={7837,8432,9435};
    r.insert(8432);
    madi::EXPECT!(r.rank==2 && r.records[2]==8432);
    r.insert(9000);
    madi::EXPECT!(r.rank==3 && r.records[2]==8432);
    r.insert(6999);
    madi::EXPECT!(r.rank==0 && r.records[1]==7837 && r.records[2]==8432);
    constexpr unsigned sounds[]{3564,3562,3563,3565,3566};
    constexpr unsigned awards[]{0,2,3,1,4};
    for(unsigned i=0;i<5;++i){
        completion reward{};
        reward.bonus=(1u<<i)-1;
        madi::EXPECT!(reward.settle(8432)==sounds[i] && reward.award==awards[i]);
    }
    using namespace mojo::save;
    best_times times{r.records};
    auto data=codec<best_times>::encode(times);
    madi::REQUIRE!(data.has_value());
    madi::EXPECT!(codec<best_times>::decode(*data)==times && !codec<campaign>::decode(*data));
    data->back()^=std::byte{1};
    madi::EXPECT!(!codec<best_times>::decode(*data));
    times.stage(0)={10,9,0};
    madi::EXPECT!(!codec<best_times>::encode(times));
    times.stage(0)={10,0,15};
    madi::EXPECT!(!codec<best_times>::encode(times));
}
[[=madi::Suite{"stage", "transport ring stagger and bounded bursts"}]] void transport_particles(){
    mojo::effects::explosions fx{};
    fx.transport({},50,true);
    auto &ring=fx.slots[0];
    madi::REQUIRE!(ring.ring && ring.emitted==1 && fx.size()==3);
    fx.tick();
    fx.tick();
    madi::EXPECT!(ring.emitted==1);
    fx.tick();
    madi::EXPECT!(ring.emitted==2);
    fx.transport({},50,true);
    madi::EXPECT!(!fx.slots[1].active);
    for(unsigned tick=0;tick<250;++tick){
        if(tick<25)
            fx.transport({},17,false);
        fx.tick();
        unsigned drawn=0;
        auto count=[&](point, float, float){++drawn;};
        fx.draw(.5f,count);
        fx.draw(.5f,count,true);
        madi::REQUIRE!(drawn<=fx.size());
    }
    madi::EXPECT!(!fx.size());
}
[[=madi::Suite{"stage", "menu edges freeze cancel and restart"}]] void restart() {
    board b{};
    b.stages[0].help="Test";
    b.stages[0].layout.initial = {0, 0, 345};
    b.stages[0].layout.yaw = 257.1f;
    auto w = start(b);
    TickEvents e{};
    mojo::input_packet pad{};
    pad.axes = {168, 168, 255, 0};
    step(w, b, pad, e);
    madi::EXPECT!(w.yaw<257.1f && w.pitch>116 && w.velocity.x==0 && w.velocity.y==0);
    auto tap = [&](unsigned key) {
        step(w, b, {key, key}, e);
        step(w, b, {0,0,key}, e);
    };
    tap(8);
    auto frozen = w;
    for (unsigned i = 0; i < mojo::pause_menu::retry; ++i)
        tap(64);
    step(w,b,{16384,16384},e);
    madi::REQUIRE!(w.flow==phase::paused && w.selection==mojo::pause_menu::retry);
    step(w,b,{0,0,16384},e);
    madi::EXPECT!(w.flow==phase::confirm && w.ms==frozen.ms && w.position==frozen.position);
    step(w,b,{0,0,16384|4096},e);
    madi::EXPECT!(w.flow==phase::confirm && !e.sound);
    tap(4096);
    madi::EXPECT!(w.flow==phase::paused && w.selection==0);
    w = frozen;
    for (unsigned i = 0; i < mojo::pause_menu::retry; ++i)
        tap(64);
    tap(16384);
    auto restore = w;
    tap(16384);
    auto after = w;
    madi::EXPECT!(w.flow==phase::retry_close && !e.restarted && e.sound==3548);
    w = restore;
    tap(16384);
    madi::REQUIRE!(w==after && !e.restarted);
    for(unsigned i=0;i<40;++i)
        step(w,b,{8,8},e);
    madi::REQUIRE!(w.flow==phase::retry_close && w.blend==1 && !e.restarted && w.position==frozen.position);
    step(w,b,{},e);
    madi::REQUIRE!(e.restarted && !e.sound && w.flow==phase::retry_open && !w.ms);
    madi::EXPECT!(w.position==b.stages[0].layout.initial && w.yaw==b.stages[0].layout.flyby_yaw);
    b.stages[0].ground_contacts=floor_mesh();
    unsigned first_hit=0;
    for(unsigned i=1;i<=63;++i) {
        step(w,b,{},e);
        if(!first_hit && e.contact==27)
            first_hit=i;
        if(i==40)
            madi::REQUIRE!(w.flow==phase::stage_in && !w.ms && !w.energy.spent);
    }
    // A 345-unit drop reaches the synthetic floor during the stage-card fade.
    madi::EXPECT!(first_hit==47);
    madi::REQUIRE!(w.flow==phase::stage_hold && !w.ms && !w.energy.spent);
    step(w,b,{16384,16384},e);
    madi::REQUIRE!(w.flow==phase::approach && e.sound==3548);
    for(unsigned i=0;i<67;++i)
        step(w,b,{},e);
    madi::EXPECT!(w.flow==phase::help && !w.ms && w.yaw==257.1f);
}
[[=madi::Suite{"stage", "disc pair advances and final glyph width"}]] void text_width() {
    mojo::effects::font_metrics metrics{};
    blob data(9616);
    put(data,0,96u | (22u<<16));
    put(data,4,3);
    data[19+4*34]=std::byte{12};
    data[400+33*96+34]=std::byte{8};
    data[400+34*96+34]=std::byte{10};
    madi::REQUIRE!(metrics.load(data,22));
    madi::EXPECT!(metrics.width("")==0 && metrics.width("B")==12 && metrics.width("ABB")==30);
    metrics.letters['?' - 32].w = 7;
    metrics.travel[96 * ('?' - 32) + ('?' - 32)] = 3;
    madi::EXPECT!(metrics.width("\x01\xff") == 10 && metrics.width(std::string_view("\0", 1)) == 7);
    madi::EXPECT!(metrics.index(char(127)) == 95 && metrics.index(' ') == 0);
    metrics.travel[96 * ('?' - 32)] = 6;
    metrics.travel['B' - 32] = 4;
    unsigned drawn = 0;
    float right = 0;
    metrics.layout("\xff B", 10, .5f, [&](float x, auto glyph) noexcept {
        ++drawn;
        right = x + .5f * glyph.w;
    });
    madi::EXPECT!(drawn == 2 && right == 21 && metrics.width("\xff B") == 22);
    madi::EXPECT!(!metrics.load(data,33));
    data.pop_back();
    madi::EXPECT!(!metrics.load(data,22));
}
[[=madi::Suite{"stage", "generic element traits, Z offsets, award order and missing Objects"}]] void element_layout_rules() {
    auto put_f = [](blob &d, unsigned off, float v) { put(d, off, std::bit_cast<unsigned>(v)); };
    blob grid_raw(300 + 36 + 5 * 4);
    put(grid_raw, 92, 1);
    put_f(grid_raw, 12, 605.f);
    put_f(grid_raw, 16, 116.f);
    put(grid_raw, 0x8c, 420);
    put(grid_raw, 0x94, 21000);
    put(grid_raw, 0x11c, 30);
    constexpr std::array<unsigned, 4> order{3, 1, 0, 2};
    for (unsigned i = 0; i < 4; ++i)
        put(grid_raw, 268 + 4 * i, order[i]);
    // Layer: 1x1 at origin {0,0,10}, stride=4, height=+100, transporter (kind 25 -> grid_z +30).
    put_f(grid_raw, 308, 10.f);
    put(grid_raw, 324, 1);
    put(grid_raw, 328, 1);
    put(grid_raw, 332, 4);
    grid_raw[336] = std::byte{25};
    put(grid_raw, 340, 100);
    auto g = Grid::parse(grid_raw);
    madi::REQUIRE!(g);

    // Stage without Objects child 6 (like 1-9 / Group 110) must parse cleanly.
    auto no_obj = StageLayout::parse(*g, nullptr);
    madi::REQUIRE!(no_obj && no_obj->elements.size() == 1 && no_obj->rocks.empty());
    madi::EXPECT!(no_obj->elements[0].kind == 25 && no_obj->elements[0].center.z == 140.f);
    madi::EXPECT!(no_obj->infuser_award_order == std::array<unsigned char, 4>{3, 1, 0, 2});

    // Objects with red block (+25), key (+0), star (+0), and 4 moon rocks (Stage 1-8 count).
    blob obj_raw(296 + 4 * 4 + 4 * 44 + 7 * 36);
    put(obj_raw, 288, 4);
    auto write_set = [&](unsigned off, unsigned kind, unsigned n) {
        put(obj_raw, off + 32, n);
        put(obj_raw, off + 36, kind);
        for (unsigned i = 0; i < n; ++i) {
            put_f(obj_raw, off + 44 + 36 * i + 0, 50.f * float(i));
            put_f(obj_raw, off + 44 + 36 * i + 8, 200.f);
            put_f(obj_raw, off + 44 + 36 * i + 20, 45.f);
        }
    };
    unsigned cur = 296 + 4 * 4;
    write_set(cur, unsigned(element_kind::red), 1);
    cur += 44 + 36;
    write_set(cur, unsigned(element_kind::key), 1);
    cur += 44 + 36;
    write_set(cur, unsigned(element_kind::yellow_star), 1);
    cur += 44 + 36;
    write_set(cur, moon_rock, 4);
    auto objs = Objects::parse(obj_raw);
    madi::REQUIRE!(objs);

    auto with_obj = StageLayout::parse(*g, &*objs);
    madi::REQUIRE!(with_obj && with_obj->elements.size() == 4 && with_obj->rocks.size() == 4);
    madi::EXPECT!(with_obj->elements[1].kind == 1 && with_obj->elements[1].center.z == 225.f);
    madi::EXPECT!(with_obj->elements[2].kind == 15 && with_obj->elements[2].center.z == 200.f);
    madi::EXPECT!(with_obj->elements[3].kind == 20 && with_obj->elements[3].center.z == 200.f);
    madi::EXPECT!(with_obj->elements[3].rotation == 45.f);

    put(grid_raw, 268, 4);
    madi::EXPECT!(!StageLayout::parse(*Grid::parse(grid_raw)));
}
[[=madi::Suite{"stage","actor slots preserve disc order through the final byte index"}]]
void actor_slots() {
    StageLayout l{};
    l.elements.resize(max_elements);
    l.elements.front().kind=21;
    l.elements[7].kind=36;
    l.elements.back().kind=22;
    madi::REQUIRE!(l.link_actors() && l.actors.size()==3);
    madi::EXPECT!(l.actors.front()==0 && l.actors[1]==7 && l.actors.back()==255);
    l.elements.push_back({{},23});
    madi::EXPECT!(!l.link_actors());
    l.elements.clear();
    madi::EXPECT!(l.link_actors() && l.actors.empty());
}
[[=madi::Suite{"stage","enemy contacts precede teleport and resume at the exit"}]]
void portal_enemies() {
    board b{};
    auto &l=b.stages[0].layout;
    l.initial={-200,0,30};
    l.elements={{{0,0,30},25},{{200,0,30},25},{{200,0,30},36}};
    l.death_cost=60;
    madi::REQUIRE!(l.link_actors());
    auto w=start(b);
    TickEvents e{};
    w.position=l.elements[0].center;
    w.enemies[0].position=w.position;
    step(w,b,{},e);
    madi::EXPECT!(e.shatter && !e.portal_sound && !w.traveling());
    w=start(b);
    w.position=l.elements[0].center;
    step(w,b,{},e);
    madi::REQUIRE!(w.hidden() && e.portal_sound);
    for (unsigned i=0;i<60 && w.hidden();++i) step(w,b,{},e);
    madi::REQUIRE!(w.travel==World::transit::arriving && e.relocated);
    step(w,b,{},e);
    madi::REQUIRE!(e.shatter && w.respawn && !w.traveling());
    for (unsigned i=0;i<60;++i) step(w,b,{},e);
    madi::EXPECT!(w.position==l.initial && !w.hidden() && !w.traveling());
}
[[=madi::Suite{"stage", "paired transport boundary, cooldown, return and restore"}]] void portals() {
    board b{};
    auto &l = b.stages.front().layout;
    l.initial = {0,0,30};
    l.elements = {{{0,0,30},25}};
    madi::EXPECT!(!l.link_actors());
    l.elements.push_back({{200,0,30},25});
    madi::REQUIRE!(l.link_actors());
    auto w = start(b);
    TickEvents e{};
    w.position.x = 25;
    madi::EXPECT!(!transport_step(w,w,l,e));
    w.position.x = 0;
    step(w,b,{},e);
    madi::REQUIRE!(e.sound==3530 && w.hidden() && w.velocity==point{});
    auto replay = w;
    unsigned bursts=0, arrivals=0;
    for(unsigned i=0;i<110 && w.traveling();++i) {
        TickEvents again{};
        step(w,b,{},e);
        step(replay,b,{},again);
        madi::REQUIRE!(w==replay && e==again && !e.sound);
        bursts+=e.portal_burst;
        arrivals+=e.relocated;
    }
    madi::EXPECT!(w.travel==World::transit::wait_exit);
    madi::EXPECT!(bursts==1 && arrivals==1 && !w.hidden() && w.position.x==200);
    // No floor in this fixture. Arrival has gravity even while steering is locked.
    madi::EXPECT!(w.position.z<30 && w.velocity.z<0);
    w.position=l.elements.back().center;
    madi::EXPECT!(!transport_step(w,w,l,e));
    w.position.x+=26;
    madi::EXPECT!(!transport_step(w,w,l,e));
    w.position.x-=26;
    madi::EXPECT!(transport_step(w,w,l,e) && e.sound==3530 && w.endpoint==1);
}
[[=madi::Suite{"stage", "rotated layers share the draw and contact axes"}]] void layer_basis() {
    element block{{},1,45};
    auto p = block.global({25,0,0});
    madi::EXPECT!(p.x < -17 && p.y > 17 && std::abs(p.x+p.y)<.001f);
    madi::EXPECT!(squared(block.local(p)-point{25,0,0})<.00001f);
}
[[=madi::Suite{"stage", "infuser particle history and color change radii"}]] void color_effects() {
    mojo::effects::star_orbit orbit{};
    mojo::effects::random_sequence rng{};
    for (unsigned i=0;i<30;++i)
        orbit.tick(rng);
    unsigned count=0;
    orbit.draw({},.5f,[&](point p,float size,float alpha){
        ++count;
        madi::EXPECT!(finite(p) && size>0 && alpha>0 && alpha<=1);
    });
    madi::EXPECT!(count==orbit.capacity);
    marble_state g{};
    g.pending_color=blue;
    g.color_changing=true;
    for (unsigned i=0;i<22;++i)
        advance_color_fx(g);
    madi::EXPECT!(g.color_phase==1 && g.spark_alpha<=.1f);
    advance_color_fx(g);
    madi::EXPECT!(g.color_phase==2 && g.orbit_radius==500 && g.color==red);
    for (unsigned i=0;i<25;++i)
        advance_color_fx(g);
    madi::EXPECT!(g.color==blue && !g.color_changing && g.orbit_radius==28.49f);
}
[[=madi::Suite{"stage", "infuser transition, high-slot mask and X selector"}]] void infusers_and_selector() {
    board b{};
    b.block = floor_mesh();
    b.wall = floor_mesh();
    b.stages[0].ground_contacts = wide_floor();
    auto &l = b.stages[0].layout;
    l.target = 30;
    l.initial = {0, 0, 19};
    // Place 70 placeholder red blocks away from spawn so a green block lives above slot 64 (slot 70),
    // and place a green star infuser (kind 18) right at spawn.
    l.elements.push_back({{}, unsigned(element_kind::green_star)});
    for (unsigned i = 1; i < 70; ++i)
        l.elements.push_back({{5000.f, 0.f, 0.f}, unsigned(element_kind::red)});
    l.elements.push_back({{300.f, 0.f, 19.f}, unsigned(element_kind::green)});

    auto w = start(b);
    TickEvents e{};
    step(w, b, {}, e);
    madi::EXPECT!(e.infuser_sound == 3505 && w.color_changing && w.pending_color == green &&
                  w.color_phase == 1 && !w.broken.test(0));
    // Re-triggering same pending color on next tick must not re-fire SFX.
    step(w, b, {}, e);
    madi::EXPECT!(!e.infuser_sound);
    for (unsigned i = 0; i < 60 && w.color_changing; ++i)
        step(w, b, {}, e);
    madi::REQUIRE!(!w.color_changing && w.color == green && w.orbit_radius == 28.49f);

    // Move to the green block at slot 70 (second 64-bit word of element_mask) and break it.
    w.position = {300.f, 0.f, 19.f};
    step(w, b, {}, e);
    madi::EXPECT!(e.destroyed && e.destroyed.test(70) && e.destroyed.count() == 1 && w.broken.test(70));

    // Bonus Infuser Selector on 'X' (select_btn = 1): PS2 order Yellow(3), Blue(2), Red(0), Green(1).
    w.result.bonus = bonus_bit_for(red) | bonus_bit_for(blue) | bonus_bit_for(yellow);
    auto avail = available_infusers(w.result.bonus);
    madi::REQUIRE!(avail.size() == 3 && avail[0] == yellow && avail[1] == blue &&
                   avail[2] == red);
    step(w, b, {1, 1}, e);
    madi::REQUIRE!(w.flow == phase::infuser_select && w.goal.bonus_cursor == 0);
    // Cancel via Triangle (4096) preserves all bits.
    step(w, b, {64, 64}, e);
    madi::EXPECT!(e.sound == 3547 && w.goal.bonus_cursor == 1);
    step(w, b, {4096, 4096}, e);
    madi::EXPECT!(w.flow == phase::playing && e.sound == 3548 &&
                  w.result.bonus == (bonus_bit_for(red) | bonus_bit_for(blue) | bonus_bit_for(yellow)));
    // Reopen, pick Yellow (cursor 0) and confirm with Cross (16384).
    step(w, b, {1, 1}, e);
    step(w, b, {16384, 16384}, e);
    madi::EXPECT!(w.flow == phase::playing && e.action_sound == 3507 && !e.infuser_sound && w.pending_color == yellow &&
                  w.color_changing && !(w.result.bonus & bonus_bit_for(yellow)));
    // Finish transition, then selecting Yellow again must not waste an already-held bit if re-granted.
    for (unsigned i = 0; i < 60 && w.color_changing; ++i)
        step(w, b, {}, e);
    w.result.bonus |= bonus_bit_for(yellow);
    step(w, b, {1, 1}, e);
    step(w, b, {16384, 16384}, e);
    madi::EXPECT!(!e.infuser_sound && (w.result.bonus & bonus_bit_for(yellow)));
}
[[=madi::Suite{"stage", "key and lock yellow-color gate cues and HUD states"}]] void key_and_lock() {
    board b{};
    b.wall = floor_mesh();
    b.block = floor_mesh();
    b.stages[0].ground_contacts = wide_floor();
    auto &l = b.stages[0].layout;
    l.target = 30;
    l.initial = {0.f, 0.f, 19.f};
    l.elements = {{{}, unsigned(element_kind::key)},
                  {{300.f, 0.f, 19.f}, unsigned(element_kind::lock)},
                  {{600.f, 0.f, 19.f}, unsigned(element_kind::key)}};

    auto w = start(b);
    w.velocity = {10.f, 0.f, 0.f};
    TickEvents e{};
    // Wrong color bounces off key (3525) and lock (3525) and starts pulse state 3.
    step(w, b, {}, e);
    madi::EXPECT!(e.contact == 5 && e.impact_sound == 3525 && w.pulse.state[0] == 3 && !w.goal.held_key);
    w.grounded = 0;
    w.block_top = 0;
    w.position = {300.f, 0.f, 19.f};
    w.velocity = {10.f, 0.f, 0.f};
    step(w, b, {}, e);
    madi::EXPECT!(e.contact == 5 && e.impact_sound == 3525 && w.pulse.state[1] == 3);

    // Yellow Mojo without a key bounces off the lock with 3524.
    w.color = yellow;
    w.grounded = 0;
    w.block_top = 0;
    w.position = {300.f, 0.f, 19.f};
    w.velocity = {10.f, 0.f, 0.f};
    step(w, b, {}, e);
    madi::EXPECT!(e.contact == 5 && e.impact_sound == 3524 && w.pulse.state[1] == 3 && !w.broken.test(1));

    // Yellow Mojo picks up key -> mode 1 -> settles at corner icon (mode 2).
    w.grounded = 0;
    w.block_top = 0;
    w.position = {0.f, 0.f, 19.f};
    w.velocity = {};
    step(w, b, {}, e);
    madi::EXPECT!(w.goal.held_key && e.action_sound == 3517 && e.destroyed.test(0) && w.goal.key_hud_mode == 1);
    for (unsigned i = 0; i < 40 && w.goal.key_hud_mode == 1; ++i)
        step(w, b, {}, e);
    madi::EXPECT!(w.goal.key_hud_mode == 2);

    // Duplicate key while holding a key bounces (3526) and pulses key_scale.
    w.grounded = 0;
    w.block_top = 0;
    w.position = {600.f, 0.f, 19.f};
    w.velocity = {10.f, 0.f, 0.f};
    step(w, b, {}, e);
    madi::EXPECT!(e.impact_sound == 3526 && w.goal.key_pulse_rate != 0.f && !w.broken.test(2));

    // Opening lock consumes held key -> mode 3 -> returns to idle mode 0.
    w.grounded = 0;
    w.block_top = 0;
    w.position = {300.f, 0.f, 19.f};
    w.velocity = {};
    step(w, b, {}, e);
    madi::EXPECT!(!w.goal.held_key && e.action_sound == 3518 && e.destroyed.test(1) && w.goal.key_hud_mode == 3);
    for (unsigned i = 0; i < 40 && w.goal.key_hud_mode == 3; ++i)
        step(w, b, {}, e);
    madi::EXPECT!(w.goal.key_hud_mode == 0);
}
[[=madi::Suite{"stage", "bonus stage countdown, infuser order and no repeat awards"}]] void bonus_and_awards() {
    board b{};
    b.stages.resize(3);
    b.block = floor_mesh();
    b.wall = floor_mesh();
    for (auto &st : b.stages)
        st.ground_contacts = wide_floor();
    // Stage 0: custom order {Yellow, Red, Blue, Green}; beat par -> awards Yellow (bit 4, cue 3563).
    b.stages[0].layout.target = 10;
    b.stages[0].layout.infuser_award_order = {3, 0, 2, 1};
    b.stages[0].layout.elements = {{{0.f, 0.f, 5000.f}, 1}};
    // Stage 1: Bonus Stage (ice only, target 1s = 1000ms).
    b.stages[1].layout.target = 1;
    b.stages[1].layout.initial = {0.f, 0.f, 400.f};
    b.stages[1].layout.elements = {{{1000.f, 0.f, 0.f}, 5}, {{2000.f, 0.f, 0.f}, 5}};
    // Stage 2: normal stage -> next par beat awards next unowned infuser (Blue = 3562).
    b.stages[2].layout.target = 10;
    b.stages[2].layout.infuser_award_order = {3, 0, 2, 1};
    b.stages[2].layout.elements = {{{0.f, 0.f, 5000.f}, 1}};

    // Target-time crossed cue fires once on non-bonus stage.
    auto timer_probe = start(b, 0);
    timer_probe.ms = 9996;
    TickEvents e{};
    step(timer_probe, b, {}, e);
    madi::EXPECT!(timer_probe.goal.target_missed && e.target_sound);
    step(timer_probe, b, {}, e);
    madi::EXPECT!(!e.target_sound);

    auto w = start(b, 0);
    w.flow = phase::complete;
    w.goal.count = {};
    w.ms = 8000;
    unsigned stage0_sound = 0;
    for (unsigned i = 0; i < 700 && w.flow == phase::complete; ++i) {
        step(w, b, {}, e);
        if (e.sound)
            stage0_sound = e.sound;
    }
    madi::REQUIRE!(stage0_sound == 3563 && w.result.bonus == bonus_bit_for(yellow) && w.goal.stage == 1);
    madi::EXPECT!(w.goal.is_bonus && w.goal.final_blocks && w.ms == 1000);

    // Retry must keep prior unlocked bonus bits.
    auto retry_test = w;
    enter(retry_test, b);
    madi::EXPECT!(retry_test.result.bonus == bonus_bit_for(yellow));

    // Bonus timeout without clearing ice completes peacefully without reward or best time.
    auto bonus_fail = w;
    bonus_fail.flow = phase::playing;
    for (unsigned i = 0; i < 100 && bonus_fail.flow == phase::playing; ++i) {
        step(bonus_fail, b, {}, e);
        madi::EXPECT!(!bonus_fail.energy.spent);
    }
    madi::REQUIRE!(bonus_fail.flow == phase::complete && !bonus_fail.ms && !bonus_fail.goal.bonus_cleared && e.cleared);
    unsigned bonus_fail_sound = 0;
    for (unsigned i = 0; i < 700 && bonus_fail.flow == phase::complete; ++i) {
        step(bonus_fail, b, {}, e);
        if (e.sound)
            bonus_fail_sound = e.sound;
        madi::EXPECT!(!e.ranked);
    }
    madi::EXPECT!(!bonus_fail_sound && bonus_fail.result.bonus == bonus_bit_for(yellow) && bonus_fail.goal.stage == 2);

    // Bonus clear (all ice broken) awards next infuser (Red = 3564) and advances to Stage 2.
    w.goal.bonus_cleared = true;
    w.goal.count = {};
    w.flow = phase::complete;
    unsigned bonus_win_sound = 0;
    for (unsigned i = 0; i < 700 && w.flow == phase::complete; ++i) {
        step(w, b, {}, e);
        if (e.sound)
            bonus_win_sound = e.sound;
    }
    madi::REQUIRE!(bonus_win_sound == 3564 && w.goal.stage == 2 &&
                   w.result.bonus == (bonus_bit_for(yellow) | bonus_bit_for(red)));

    // Stage 2 under par picks the next unowned infuser (Blue = 3562), never repeating prior unlocks.
    w.flow = phase::complete;
    w.goal.count = {};
    w.ms = 7500;
    unsigned stage2_sound = 0;
    for (unsigned i = 0; i < 700 && w.flow == phase::complete; ++i) {
        step(w, b, {}, e);
        if (e.sound)
            stage2_sound = e.sound;
    }
    madi::EXPECT!(stage2_sound == 3562 &&
                  w.result.bonus == (bonus_bit_for(yellow) | bonus_bit_for(red) | bonus_bit_for(blue)));
}
[[=madi::Suite{"stage", "10000-tick World determinism and MemoryBus rollback proof"}]] void rollback_10k() {
    struct [[=sunna::wire{}]] input_msg {
        unsigned tick;
        mojo::input_packet pad;
    };
    board b{};
    b.block = floor_mesh();
    b.wall = floor_mesh();
    b.stages[0].ground_contacts = wide_floor();
    b.stages[0].layout.target = 120;
    b.stages[0].layout.initial = {0.f, 0.f, 19.f};
    b.stages[0].layout.elements = {{{20.f, 0.f, 19.f}, unsigned(element_kind::yellow_star)},
                                   {{45.f, 0.f, 19.f}, unsigned(element_kind::key)},
                                   {{70.f, 0.f, 19.f}, unsigned(element_kind::lock)},
                                   {{95.f, 0.f, 19.f}, unsigned(element_kind::yellow)}};

    auto script = [](unsigned t) noexcept {
        mojo::input_packet p{};
        if (t == 50)
            p.held = p.pressed = 16384; // Boost across triggers
        else if (t >= 10 && t < 300)
            p.axes = {255, 128, 128, 128};
        else if (t == 500)
            p.held = p.pressed = 1; // Open earned infusers
        else if (t == 510) {
            p.direct=9+blue;
            p.held=p.pressed=16384;
        }
        if(t>=300 && t<480) {
            p.look_x=t%2?71:-35;
            p.look_y=t%2?3:-3;
            p.wheel=t%2?5:-5;
        }
        return p;
    };

    std::vector<hoshino::hash128> expected_hashes(10001);
    auto a = start(b), c = start(b);
    a.result.bonus = c.result.bonus = bonus_bit_for(red) | bonus_bit_for(blue);
    expected_hashes[0] = hoshino::state_hash128(std::as_bytes(std::span(&a, 1)));
    bool alloc_ok = false;
    auto audit = madi::bench::count([&] {
        TickEvents ea{}, ec{};
        for (unsigned t = 1; t <= 10000; ++t) {
            auto pad = script(t);
            step(a, b, pad, ea);
            step(c, b, pad, ec);
            if (a != c || ea != ec)
                return;
        }
        alloc_ok = true;
    });
    madi::REQUIRE!(audit && audit->allocations_tracked && !audit->allocations && alloc_ok);

    // Record per-tick state hashes cleanly, then verify forced MemoryBus packet loss/reordering rollbacks.
    auto ref = start(b);
    ref.result.bonus = bonus_bit_for(red) | bonus_bit_for(blue);
    for (unsigned t = 1; t <= 10000; ++t) {
        TickEvents e{};
        step(ref, b, script(t), e);
        expected_hashes[t] = hoshino::state_hash128(std::as_bytes(std::span(&ref, 1)));
    }
    madi::EXPECT!(hoshino::state_hash128(std::as_bytes(std::span(&a, 1))) == expected_hashes[10000]);

    sunna::memory_bus bus({.seed = 99,
                           .max_nodes = 2,
                           .capacity = 256,
                           .link = {.loss_ppm = 100000,
                                    .latency = sunna::usec{20000},
                                    .jitter = sunna::usec{15000},
                                    .reorder_ppm = 200000,
                                    .reorder_delay = sunna::usec{30000},
                                    .duplicate_ppm = 100000}});
    auto tx = bus.attach(), rx = bus.attach();
    madi::REQUIRE!(tx && rx);

    auto client = start(b);
    client.result.bonus = bonus_bit_for(red) | bonus_bit_for(blue);
    constexpr std::array depths{1u, 4u, 8u, 16u, 32u};
    unsigned window = 0;
    for (unsigned t0 = 0; t0 < 10000;) {
        const unsigned depth = std::min(depths[window++ % depths.size()], 10000u - t0);
        auto checkpoint = std::bit_cast<solo::image>(client);
        // Client predicts neutral inputs first; mispredicts whenever script != {} trigger rollback.
        for (unsigned i = 0; i < depth; ++i) {
            TickEvents e{};
            step(client, b, {}, e);
        }
        std::array<mojo::input_packet, 32> history{};
        std::array<bool, 32> seen{};
        auto present = std::span(seen).first(depth);
        for (unsigned attempt = 0; attempt < 32 && !std::ranges::all_of(present, std::identity{}); ++attempt) {
            for (unsigned i = 0; i < depth; ++i)
                if (!present[i]) {
                    input_msg msg{t0 + i + 1, script(t0 + i + 1)};
                    madi::REQUIRE!(tx->send(rx->local_address(), std::as_bytes(std::span(&msg, 1)), {}));
                }
            bus.advance(sunna::usec{100000});
            rx->receive(
                [&](const sunna::datagram_view &d) noexcept {
                    auto msg = sunna::decode<input_msg>(d.bytes);
                    if (msg && t0 < msg->tick && msg->tick <= t0 + depth) {
                        history[msg->tick - t0 - 1] = msg->pad;
                        seen[msg->tick - t0 - 1] = true;
                    }
                },
                256);
        }
        madi::REQUIRE!(std::ranges::all_of(present, std::identity{}));
        client = std::bit_cast<World>(checkpoint);
        for (unsigned i = 0; i < depth; ++i) {
            TickEvents e{};
            step(client, b, history[i], e);
            auto h = hoshino::state_hash128(std::as_bytes(std::span(&client, 1)));
            madi::REQUIRE!(h == expected_hashes[t0 + i + 1]);
        }
        t0 += depth;
    }
    madi::EXPECT!(hoshino::state_hash128(std::as_bytes(std::span(&client, 1))) == expected_hashes[10000]);
}
}
