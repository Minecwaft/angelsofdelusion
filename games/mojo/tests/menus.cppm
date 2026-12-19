export module mojo_tests.menus;
import std;
import mojo.live;
import mojo.lobby;
import miyu;
import norma;
import nangong;
import hoshino;
import mojo.online;
import sunna;
import rio;
import rio.windows;
import mojo.render;
import mojo.preview_scenes;
import mojo.input;
import mojo.debug;
import aria;
import mojo.save;
import mojo.coop;
import mojo.stage;
import mojo.effects;
import madi.bench;
import madi;

export namespace mojo_tests::menus {
[[=madi::Suite{"coop","spatial listener, distance, movement and spectator focus"}]]
void sound_positions() {
    using namespace mojo;
    live::sound_field field{};
    field.focus=0;
    live::emitter hit{1,{300,0,0}};
    auto t=field.locate(hit);
    madi::EXPECT!(t.azimuth==90 && t.level==.53125f && t.blend==1);
    field.positions[1]={0,0,550};
    madi::EXPECT!(field.locate(hit)==t);
    hit.follows=true;
    t=field.locate(hit);
    madi::EXPECT!(t.elevation==90 && t.level==.25f);
    field.positions[1]={0,0,0};
    madi::EXPECT!(field.locate(hit).blend==0);
    field.positions[1]={0,100000,0};
    field.yaw=90;
    t=field.locate(hit);
    madi::EXPECT!(t.level>=.0625f && t.level<.063f && t.azimuth<-89);
    field.headphones=false;
    madi::EXPECT!(field.locate(hit).blend==0);
    field.focus=1;
    madi::EXPECT!(field.locate(hit).level<0);
}
[[=madi::Suite{"coop","offline paired cue routing and moving source lifetime"}]]
void paired_sounds() {
    using namespace mojo;
    for(unsigned local:{0u,1u}) {
        auto session=std::make_unique<live::audio_session>();
        auto &s=*session;
        for(auto &clip:s.effects.sounds) {
            clip.channels=1;clip.step=rio::unity;clip.decoded.assign(2048,1000);
        }
        madi::REQUIRE!(s.effects.bind(s.controller,0));
        // Fake device status only. No WASAPI worker runs.
        s.output.state.store(rio::device_state::running);
        auto remote=1-local;
        s.field.focus=local;
        s.field.visible=1u<<remote;
        s.field.positions[remote]={300,0,0};
        online::pose pose{};
        sim::World ball{};
        ball.position=s.field.positions[remote];
        pose.balls[remote].save(ball);
        std::array<sim::TickEvents,2> events{};
        events[remote].play(3527,true);
        events[remote].play(3527);
        events[remote].play(3517);
        events[remote].play(3518);
        events[local].play(3527,true);
        auto &t=s.sources;
        // Simulate one missing reply ahead of the two spatial voices.
        t.head=unsigned(t.pending.size())-1;
        t.tail=t.head+1;
        t.pending.back().sequence=0;
        madi::REQUIRE!(s.confirm(0,events[local],0,false,nullptr,events,&pose));
        madi::EXPECT!(t.tail==t.pending.size()+2 && t.pending[0].origin.follows && !t.pending[1].origin.follows);
        rio::planar output{};
        madi::REQUIRE!(s.mixer.render(output,256));
        s.update_sources();
        madi::EXPECT!(t.head==t.tail && s.mixer.counters().peak==5);
        ++t.life[remote];
        t.refresh=0;s.update_sources();
        unsigned active=0;
        for(auto &v:t.voices) if(v.sequence) {++active;madi::EXPECT!(!v.origin.follows);}
        madi::EXPECT!(active==1);
        t.tail=t.head+unsigned(t.pending.size());
        auto before=t.tail;
        madi::EXPECT!(s.remember(rio::u64{99},{remote},{.level=1},cue::turbo,0).has_value());
        madi::EXPECT!(t.tail==before);
        s.reset_field();s.update_sources();
        for(auto &v:t.voices) madi::EXPECT!(!v.sequence);
    }
}
[[=madi::Suite{"coop","predicted impacts survive replay, suppression and simultaneous wall contact"}]]
void impact_delivery() {
    using namespace mojo;
    for(unsigned local:{0u,1u}) {
        live::impact_history h{};
        std::array<sim::TickEvents,2> e{};
        e[0].pair_hits=2;
        e[1].impact_sound=3501;
        unsigned wall=0,pair=0,motor=0;
        auto play=[&](unsigned cue,unsigned,sim::point)->rio::result<bool> {
            wall+=cue==3501;pair+=cue==3543;return true;
        };
        for(unsigned repeat=0;repeat<5;++repeat)
            madi::EXPECT!(h.visit(1,3,local,e,{},play,[&]{++motor;}));
        madi::EXPECT!(wall==1 && pair==1 && motor==1+local);
        madi::EXPECT!(h.visit(2,3,local,e,{},play,[&]{++motor;}));
        madi::EXPECT!(wall==2 && pair==2);
        e[1].contact=26;
        madi::EXPECT!(h.visit(2,3,local,e,{},play,[&]{++motor;}));
        e[1].contact=27;
        madi::EXPECT!(h.visit(2,3,local,e,{},play,[&]{++motor;}));
        madi::EXPECT!(wall==4 && pair==2);
        e[1].impact_sound=3569;
        madi::EXPECT!(!h.visit(2,3,local,e,{},play,[&]{++motor;}));
    }
}
[[=madi::Suite{"coop","both views interpolate corrected tick pairs at display cadence"}]]
void motion_clock() {
    using namespace mojo;
    sim::board b{};
    auto link=std::make_unique<live::connection>();
    auto &f=link->frame;
    auto start=sim::start(b);
    f.confirmed.begin(start,3);
    f.count=1;
    sim::World old{},w{};
    for(unsigned hz:{60,120,144,165,180,240,360}) for(unsigned local:{0,1}) {
        f.slot=local;
        float last=-1;
        for(unsigned i=0;i<hz;++i) {
            auto us=1000000ull*i/hz;
            auto t=i*60/hz;
            f.clock={sunna::usec{1000000ull*t/60},sunna::usec{1000000ull*(t+1)/60}};
            auto &s=f.confirmed;
            auto &next=f.suffix[0];
            next=s;
            for(unsigned k:{0,1}) {
                auto &state=k?next:s;
                state.world.tick=t+k;
                auto v=start;
                for(unsigned slot:{0,1}) {
                    v.position.x=float(t+k+100*slot);
                    v.follow.x=v.position.x;
                    state.balls[slot].save(v);
                    state.cameras[slot]=v;
                }
            }
            madi::REQUIRE!(link->present(f,old,w,!i)==1);
            link->confirmed=f.confirmed.world;
            float alpha=link->sample(sunna::usec{us},old,w);
            float x=std::lerp(old.position.x,w.position.x,alpha)-100*local;
            auto other=1-local;
            float y=std::lerp(link->previous[other].position.x,link->other[other].position.x,alpha)-100*other;
            float cam=std::lerp(old.follow.x,w.follow.x,alpha)-100*local;
            madi::REQUIRE!(std::abs(x-y)<.001f && x==cam && x>last);
            if(i>1) madi::REQUIRE!(std::abs(x-last-60.f/hz)<.001f);
            last=x;
        }
        madi::EXPECT!(!link->stats.stalls && !link->stats.repeated);
    }
}
[[=madi::Suite{"menus","stage drop bounces without a stationary impact through the card and help"}]]
void stage_drop() {
    using namespace mojo;
    sim::board board{};
    auto &level=board.stages.front();
    level.help="Test";
    level.layout.initial={0,0,260};
    stage::face floor{};
    floor.normal={0,0,1};
    floor.corners[0]={-100,-100,0};floor.corners[1]={100,-100,0};floor.corners[2]={0,100,0};
    floor.radius_squared=40000;
    level.ground_contacts={{},40000,{floor}};
    for(bool direct:{false,true}) {
        auto w=sim::start(board);
        if(!direct) {
            sim::enter(w,board);
            w.flow=sim::phase::retry_open;
        }
        render::effect_state solo{},guest{};
        online::pose pose{};pose.level=&board;pose.begin(w,3);
        effects::sparks reference{};
        unsigned bounces=0;
        bool card=false,help=false;
        for(unsigned i=1;i<=240;++i) {
            input_packet pad{};
            if((w.flow==sim::phase::stage_hold && i>=155) || w.flow==sim::phase::help)
                pad.pressed=pc::accept;
            sim::TickEvents e{};
            sim::step(w,board,pad,e);
            card|=w.flow==sim::phase::stage_hold;
            help|=w.flow==sim::phase::help;
            // The entry wipe also draws from this stream. Compare just the landing tick.
            auto expected=solo.bursts.random;
            if(e.impact) {
                madi::REQUIRE!(e.contact==27 && e.impact_sound==3501 && w.velocity.z>0);
                reference.hit(expected,w.position,w.speed);
                ++bounces;
            }
            solo.advance_stage(w,e,board);
            // During the shared flyby the host owns the single landing cue.
            pose.world=w;
            for(auto &ball:pose.balls) ball.save(w);
            pose.history[i%8]={e,{}};
            guest.advance_team(pose,1,board,i,false);
            madi::REQUIRE!(!solo.contact.impact_size() && !guest.partners_fx[0].impact_size() && !guest.contact.impact_size());
            if(e.impact)
                madi::EXPECT!(solo.bursts.random.state==expected.state && guest.bursts.random.state==expected.state);
        }
        madi::EXPECT!(bounces>=2 && w.flow==sim::phase::playing && (direct || (card && help)));
        madi::EXPECT!(solo.sparks.center_count && !solo.contact.initial_drop);
        // A later vertical landing still emits, even with no horizontal speed.
        w.velocity={0,0,-24};
        w.grounded=false;
        sim::TickEvents e{};
        sim::step(w,board,{},e);
        solo.advance_stage(w,e,board);
        madi::EXPECT!(e.impact && solo.contact.impact_size());
        solo.clear_effects();
        madi::EXPECT!(solo.contact.initial_drop && !solo.contact.impact_size());
    }
}
[[=madi::Suite{"menus","moving impact sparks age through entry and freeze on pause"}]]
void entry_impacts() {
    using namespace mojo;
    sim::board board{};
    for(auto phase:{sim::phase::stage_hold,sim::phase::help,sim::phase::playing}) {
        auto w=sim::start(board);
        w.flow=phase;w.speed=4;
        render::effect_state fx{};
        sim::TickEvents e{};e.impact=1;e.contact=26;
        fx.advance_stage(w,e,board);
        madi::REQUIRE!(fx.contact.impact_size() && !fx.contact.impact[0].e.age);
        w.flow=sim::phase::paused;
        fx.advance_stage(w,{},board);
        madi::EXPECT!(!fx.contact.impact[0].e.age);
        w.flow=phase;
        fx.advance_stage(w,{},board);
        madi::EXPECT!(fx.contact.impact[0].e.age==10);
        for(unsigned i=1;i<20;++i) fx.advance_stage(w,{},board);
        madi::EXPECT!(!fx.contact.impact_size());
    }
}
[[=madi::Suite{"coop","both orbit histories match solo through color expansion and relocation"}]]
void team_orbit() {
    using namespace mojo;
    sim::board b{};
    sim::party<2> s{};
    auto v=sim::start(b);
    s.begin(v,3);
    v.pending_color=sim::green;v.color_changing=true;
    auto fx=std::make_unique<render::effect_state>();
    stage::marble_effect expected{};
    bool expanded=false,matched=true;
    auto audit=madi::bench::count([&] {
        for(unsigned i=1;i<=60;++i) {
            sim::advance_color_fx(v);
            expanded|=v.orbit_radius==500;
            v.position.x=float(i);
            for(auto &ball:s.balls) ball.save(v);
            expected.tick(v.position,v.orbit_radius);
            fx->advance_team(s,0,b,i,false);
            for(auto *orbit:{&fx->sparks,&fx->orbits[1]})
                matched &= orbit->centers==expected.centers && orbit->trails==expected.trails &&
                           orbit->samples==expected.samples && orbit->pulse==expected.pulse;
        }
    });
    madi::REQUIRE!(audit && !audit->allocations && matched && expanded && v.color==sim::green);
    s.history[61%8][1].relocated=1;
    fx->advance_team(s,0,b,61,false);
    madi::EXPECT!(fx->sparks.samples && !fx->orbits[1].samples);
}
[[=madi::Suite{"coop","solo and team camera agree and remote completion effects survive replay"}]]
void presentation_replay() {
    using namespace mojo;
    sim::board b{};
    auto solo=sim::start(b);
    solo.position.z=5000;
    sim::party<2> s{};s.level=&b;s.begin(solo,3);
    std::array<input_packet,2> pads{};
    pads[0].axes[0]=255;
    for(unsigned i=0;i<60;++i) {
        sim::TickEvents e{};
        sim::step(solo,b,pads[0],e);
        s.advance(pads);
        auto w=s.view(0);
        madi::REQUIRE!(w.position==solo.position && w.follow==solo.follow &&
                       w.yaw==solo.yaw && w.pitch==solo.pitch && w.zoom==solo.zoom);
    }
    auto fx=std::make_unique<render::effect_state>();
    auto saved=std::make_unique<render::effect_state>();
    s.world.flow=sim::phase::complete;
    s.world.result.age=20;
    for(unsigned i=0;i<2;++i) {
        auto v=s.view(i);v.origin_z=40.f+i;s.balls[i].save(v);
    }
    for(unsigned repeat=0;repeat<2;++repeat) {
        *fx=*saved;
        fx->advance_team(s,0,b,1,false);
        auto &slots=fx->bursts.slots;
        madi::REQUIRE!(slots[0].ring && slots[1].ring && !slots[2].active);
        madi::EXPECT!(slots[0].center.z==40 && slots[1].center.z==41);
    }
    s.world.flow=sim::phase::playing;
    s.history[2][1].shatter=true;
    fx->advance_team(s,0,b,2,false);
    madi::EXPECT!(fx->bursts.slots[2].center==s.view(1).position);
    s.out=1;
    fx->advance_team(s,0,b,3,false);
    madi::EXPECT!(fx->focus_slot==1 && fx->sparks.centers[0]==s.view(1).position);
}
[[=madi::Suite{"coop","lobby, shared slots and online debug policy"}]]
void lobby_save() {
    using namespace mojo;
    sim::board b{};
    auto w=sim::start(b);w.flow=sim::phase::title;
    sim::TickEvents e{};
    sim::step(w,b,{32,32},e);
    live::menu ui;
    save::service files{{}};
    auto pad=ui.filter({16384,16384},w,files);
    madi::EXPECT!(pad==input_packet{} && ui.room.screen==live::lobby::host);
    debug::selector selector;
    selector.restricted=true;
    auto before=w;
    madi::EXPECT!(!selector.apply({15,1,0x1ff0,3,true,true},w,b,{}) && w==before);
    ui.progress={1,1};
    ui.progress.energy=3100;ui.progress.turbo=5;ui.progress.bonus=3;ui.progress.balls=16;ui.progress.selected=1;
    auto original=ui.progress;
    ui.restore(w,b,{});
    sim::party<2> s{};s.level=&b;s.begin(w,3);
    auto guest=s.view(1);
    madi::EXPECT!(guest.selected==0 && guest.used==5);
    guest.used=9;guest.selected=0;s.balls[1].save(guest);
    ui.checkpoint(s.world);
    madi::EXPECT!(ui.progress==original);
    auto image=save::codec<save::campaign>::encode(ui.progress);
    madi::REQUIRE!(image);
    madi::EXPECT!(save::codec<save::campaign>::decode(*image)==original);
}
[[=madi::Suite{"coop","IPv4 and dual route invites keep lookup and admission independent"}]]
void rendezvous_invite() {
    using namespace mojo::online;
    invite offer{};
    offer.ipv4={192,0,2,4};
    offer.password[15]=std::byte{0xfa};
    offer.ticket[15]=std::byte{1};
    offer.fingerprint=0x12345678;
    auto hash=lookup(offer.password);
    for(bool dual:{false,true}) {
        if(dual) offer.address=sunna::address::loopback_v6(38462);
        auto code=offer.encode();
        auto v=invite::decode({code.data(),code.size()});
        madi::REQUIRE!(v && v->target()==sunna::address::ipv4(192,0,2,4,0));
        madi::EXPECT!(v->address==offer.address && v->fingerprint==offer.fingerprint);
        madi::EXPECT!(v->ticket==offer.ticket && lookup(v->password)==hash);
        v->password[0]=std::byte{42};
        madi::EXPECT!(lookup(v->password)!=hash);
        code[4]=L'1';
        madi::EXPECT!(!invite::decode({code.data(),code.size()}));
    }
    offer.ipv4={255,255,255,255};
    auto invalid=offer.encode();
    madi::EXPECT!(!invite::decode({invalid.data(),invalid.size()}));
}
[[=madi::Suite{"coop","invite round trip and generation checks"}]]
void lobby_invites() {
    using namespace mojo;
    online::invite offer{.address=sunna::address::loopback_v6(38462)};
    offer.ticket[15]=std::byte{34};offer.key[0]=std::byte{245};
    auto code=offer.encode();
    auto decoded=online::invite::decode({code.data(),code.size()});
    madi::REQUIRE!(decoded);
    madi::EXPECT!(decoded->address==offer.address && decoded->ticket==offer.ticket && decoded->key==offer.key);
    auto pasted=std::wstring(code.data(),code.size());
    std::ranges::replace(pasted,L'f',L'F');
    auto trimmed=online::invite::decode(L" \t"+pasted+L"\r\n");
    madi::EXPECT!(trimmed && trimmed->key==offer.key && trimmed->address==offer.address);
    madi::EXPECT!(!online::invite::decode(L" \r\n"));
    madi::EXPECT!(!online::invite::decode({code.data(),code.size()-1}));
    code.back()=L'#';
    madi::EXPECT!(!online::invite::decode({code.data(),code.size()}));
    sim::board b{};
    online::game::state state{};state.level=&b;
    state.begin(sim::start(b),3);
    std::array<online::intent,2> input{};
    input[1].pad={16384,16384};
    online::game::step(state,input,1);
    madi::EXPECT!(state.view(1).used==0);
    input[1].generation=state.generation;
    online::game::step(state,input,2);
    madi::EXPECT!(state.view(1).used==1 && !state.view(0).used);
    input[1].pad={8};
    online::game::step(state,input,3);
    madi::EXPECT!(state.world.flow==sim::phase::playing);
    input[0]=input[1];online::game::step(state,input,4);
    madi::EXPECT!(state.world.flow==sim::phase::playing);
}

[[=madi::Suite{"coop","lobby actions, invitation privacy and cancelled workers"}]]
void lobby_actions() {
    using namespace mojo;
    using live::choice;
    using live::lobby;
    using online::status;
    struct endpoint {
        std::atomic<status> state{status::connecting};
        std::atomic<bool> finished{};
        bool cancelled{},started{};
        std::optional<online::invite> guest;
        endpoint(const sim::board &,std::optional<online::invite> v,bool):guest(v) {}
        void cancel() {cancelled=true;}
        online::invite offer() {return {};}
        std::string_view error() {return "Host timeout";}
        bool start(const sim::World &) {return started=true;}
    };
    struct clipboard {
        bool writable{};
        unsigned reads{};
        std::wstring_view text;
        bool copy(std::wstring_view code) {return writable && code.size()==online::invite::length;}
        std::optional<std::size_t> paste(std::span<wchar_t> out) {
            ++reads;
            if(text.empty()) return {};
            std::ranges::copy(text,out.begin());
            return text.size();
        }
    } clip{};
    sim::board board{};
    live::menu menu{};
    auto &r=menu.room;
    auto input=std::make_unique<live::input>(false);
    save::service files{{}};
    live::lobby_controller<endpoint> controller;
    auto press=[&](unsigned key=0) {
        controller.reap();
        controller.lobby_input({key,key},menu,*input,clip,board,files,{});
    };
    r.show(lobby::host);
    press(32);
    madi::EXPECT!(r.screen==lobby::join && input->allow_paste && r.focus.kind==choice::paste);
    press(pc::accept);
    madi::EXPECT!(r.error=="Paste failed" && !controller.net && !r.retryable);
    clip.text=L"bad";
    input->receive({.type=nangong::input_kind::text,.x=22});
    press();
    madi::EXPECT!(r.error=="Invalid invite" && !controller.net);
    online::invite offer{.address=sunna::address::loopback_v6(38462)};
    offer.ticket[15]=std::byte{34};offer.key[0]=std::byte{245};
    auto code=offer.encode();
    clip.text={code.data(),code.size()};
    input->receive({.type=nangong::input_kind::text,.x=22});
    press();
    madi::EXPECT!(clip.reads==2);
    input->receive({.type=nangong::input_kind::key,.usage='V'});
    input->receive({.type=nangong::input_kind::text,.x=22});
    press();
    madi::REQUIRE!(r.screen==lobby::connecting && controller.net && controller.net->guest);
    controller.net->state=status::failed;
    press(pc::accept);
    madi::REQUIRE!(r.screen==lobby::join && r.error=="Host timeout" && r.focus.kind==choice::retry);
    clip.text=L"bad";press(pc::accept);
    madi::REQUIRE!(controller.retiring && controller.retiring->cancelled && !controller.net);
    controller.retiring->finished=true;press();
    madi::REQUIRE!(controller.net && controller.net->guest && controller.net->guest->ticket==offer.ticket && clip.reads==3);
    controller.net->state=status::connected;press();
    madi::EXPECT!(r.screen==lobby::admitted && !input->allow_paste);
    press(8192);
    madi::REQUIRE!(r.screen==lobby::join && controller.retiring);
    controller.retiring->finished=true;
    clip.text={code.data(),code.size()};press(pc::accept);press(8192);
    madi::REQUIRE!(r.screen==lobby::join && controller.retiring && controller.retiring->cancelled);
    controller.retiring->finished=true;
    press(128);
    madi::EXPECT!(r.screen==lobby::host && !controller.net);
    menu.occupied=1;menu.stages[0]=2;
    press(64);press(64);press(pc::accept);
    madi::REQUIRE!(controller.net && r.selected.kind==choice::slot);
    controller.net->state=status::failed;press();controller.retiring->finished=true;
    press(pc::accept);
    madi::EXPECT!(r.selected.kind==choice::slot && r.screen==lobby::waiting);
    press(8192);
    madi::REQUIRE!(r.screen==lobby::host && controller.retiring);
    controller.retiring->finished=true;press(16);press(16);press(pc::accept);
    madi::REQUIRE!(controller.net && r.owner && r.selected.kind==choice::fresh);
    controller.net->state=status::registering;press();
    madi::EXPECT!(!live::lobby_layout(menu).enabled({choice::copy}));
    controller.net->state=status::waiting;press();
    madi::EXPECT!(r.focus.kind==choice::copy);
    press(pc::accept);
    madi::EXPECT!(r.error=="Copy failed" && !r.copied);
    clip.writable=true;press(pc::accept);
    madi::EXPECT!(r.copied>0 && r.error.empty());
    controller.net->state=status::connected;press(pc::accept);
    madi::EXPECT!(r.focus.kind==choice::start && !menu.load_stage);
    press(pc::accept);press();
    madi::EXPECT!(r.starting && controller.net->started);
    controller.net->state=status::running;press();
    madi::EXPECT!(r.screen==lobby::playing && !controller.previous_invite);
}
[[=madi::Suite{"coop","native lobby bounds, disabled rows, transitions and allocation budget"}]]
void lobby_layouts() {
    using namespace mojo;
    using live::choice;
    using live::lobby;
    live::menu menu{};
    auto &r=menu.room;
    r.show(lobby::host);
    madi::EXPECT!(!live::lobby_layout(menu).saves_y);
    menu.occupied=(1u<<save::slots)|5;
    menu.stages[save::slots]=28;menu.stages[2]=9;
    live::lobby_layout layout(menu);
    auto first=layout.navigate({choice::fresh},1);
    madi::EXPECT!(first.kind==choice::golf);
    auto next=layout.navigate(first,1);
    madi::EXPECT!(next.kind==choice::slot && next.slot==save::slots && layout.navigate(next,1).slot==2);
    madi::EXPECT!(!layout.enabled({choice::slot,0}) && !layout.enabled({choice::slot,1}));
    menu.visible=live::page::busy;
    madi::EXPECT!(!live::lobby_layout(menu).enabled({choice::fresh}));
    menu.visible=live::page::closed;
    debug::selector draw;
    unsigned w{},h{};
    std::vector<std::byte> pixels;
    madi::REQUIRE!(draw.atlas(w,h,pixels));
    for(auto size:miyu::typeface::sizes) {
        auto &heading=draw.heading.nearest(size);
        auto &body=draw.regular.nearest(size);
        madi::REQUIRE!(heading.chars['H'].advance>0 && body.chars['W'].advance>0);
    }
    madi::EXPECT!(pixels.size()<=16u<<20);
    // The final digit must sit on the same baseline even with the descender in Stage.
    for(float scale:{.65f,.78f,1.f,1.333f,2.f}) for(bool title:{false,true}) {
        miyu::canvas paint{draw,1920,1080,0,0,scale};
        auto digit=[&](std::string_view name) {
            paint.column(name,400,49,title?26:20,0xffffff,1,1,title);
            return draw.mesh().back().y;
        };
        auto world_y=digit("World 00");
        madi::EXPECT!(world_y==digit("Stage 00"));
    }
    sim::World world{};world.flow=sim::phase::title;
    pc::interface hits;
    bool valid=true;
    auto audit=madi::bench::count([&] {
        for(auto name:{L"480p",L"720p",L"1080p",L"1200p",L"1440p",L"4k",L"ultrawide",L"odd"})
        for(unsigned mask:{0u,5u|(1u<<save::slots),(1u<<(save::slots+1))-1}) {
            menu.occupied=mask;
            auto [width,height]=*render::lobby_size(name);
            float top{},span{};
            for(auto screen:{lobby::host,lobby::join,lobby::waiting,lobby::connecting,lobby::admitted,lobby::playing})
            for(bool error:{false,true}) {
                if(error && screen!=lobby::host && screen!=lobby::join) continue;
                r.show(screen);
                if(error) {r.retryable=true;r.error="Host timeout";}
                live::begin_layout(hits,world,menu,width,height,1,1);
                valid &= !hits.armed && !hits.click;
                if(!r.browsing()) continue;
                draw.commands.clear();draw.panels.clear();
                draw.storage->vertices.clear();draw.storage->indices.clear();
                mojo::ui::draw_lobby(draw,menu,width,height,.16f,&hits);
                valid &= draw.visible() && draw.windows().size()==1 && draw.mesh().size()>100;
                live::lobby_layout current(menu);
                auto panel=draw.windows().front();
                float scale=panel.width/512;
                valid &= panel.y>=0 && panel.y+panel.height<=height;
                if(screen==lobby::host && !error) {top=panel.y;span=panel.width;}
                if(r.tabs()) valid &= panel.y==top && panel.width==span;
                if(mask==(5u|(1u<<save::slots))) valid &= scale*23>=16;
                for(auto &c:current.items) {
                    int x=int(panel.x+(c.x+c.w/2)*scale),y=int(panel.y+(c.y+c.h/2)*scale);
                    hits.pointer(x,y,1,0,1000);hits.pointer(x,y,2,1,1000);
                    valid &= (hits.take(2,1000)==c.id.target())==c.enabled;
                }
                if(r.tabs() && !error) continue; // Only a screen change cancels the press.
                hits.pointer(width/2,int(panel.y+(current.items.back().y+18)*scale),1,3,1000);
                valid &= hits.armed.has_value();
            }
        }
    });
    madi::REQUIRE!(audit && !audit->allocations && valid);
    auto in=std::make_unique<live::input>(false);
    live::input_gate gate{};
    r.show(lobby::join);
    in->debug=in->allow_paste=true;
    in->receive({.type=nangong::input_kind::text,.x=22});
    madi::EXPECT!(!in->paste_invite);
    live::begin_layout(in->layout,world,menu,640,448,1,1);
    in->layout.click=live::action{choice::paste}.target();
    (void)live::sample(*in,gate,menu,world,10,true);
    madi::EXPECT!(!in->layout.click && r.clicked.kind==choice::none);
}
[[=madi::Suite{"coop","private menus"}]]
void private_controls() {
    using namespace mojo;
    live::menu ui{};
    auto &r=ui.room;
    sim::board b{};
    live::connection link{};
    save::service files{{}};
    auto &a=link.frame.confirmed;
    a.level=&b;a.begin(sim::start(b),3);
    link.generation=a.generation;
    r.screen=live::lobby::playing;
    auto route=[&](input_packet p) {
        auto w=a.world;r.decorate(w);
        auto result=link.gameplay(p,ui,w,files);
        return online::resolve(result,0,true)==online::controls{};
    };
    r.owner=true;
    madi::EXPECT!(route({.released=8}) && r.overlay==sim::phase::paused);
    madi::EXPECT!(route({.direct=6}) && r.cursor==5 && a.world.selection==0);
    madi::EXPECT!(route({.released=16384}) && r.overlay==sim::phase::confirm);
    madi::EXPECT!(route({.released=4096}) && r.overlay==sim::phase::paused);
    madi::EXPECT!(route({.released=8}) && r.overlay==sim::phase::playing);
    madi::EXPECT!(route({.released=8}) && route({.direct=5}));
    madi::EXPECT!(route({.released=16384}) && ui.visible==live::page::options);
    ui.category(2);ui.option=1;
    auto music=ui.prefs.music;
    madi::EXPECT!(route({.pressed=64}) && route({.pressed=music?128u:32u}) && ui.prefs.music!=music);
    ui.dismiss_online();
    r.owner=false;
    madi::EXPECT!(route({.released=8}) && r.local_menu);
    madi::EXPECT!(route({.pressed=64}) && r.row==1);
    madi::EXPECT!(route({.pressed=pc::accept}) && ui.visible==live::page::options);
    madi::EXPECT!(route({.pressed=pc::zoom_in}) && ui.settings.tab==save::category::gameplay && ui.rows()==3);
    madi::EXPECT!(route({.pressed=pc::right}) && ui.prefs.sensitivity==11 && ui.prefs.stage_help==1);
    madi::EXPECT!(route({.pressed=pc::back}) && r.local_menu && ui.visible==live::page::closed);
    madi::EXPECT!(route({.pressed=8192}) && !r.local_menu);
    a.world.mods.bonus=sim::ball_flag(1)|sim::ball_flag(2);
    madi::EXPECT!(route({.released=4096}) && r.overlay==sim::phase::ball_select);
    input_packet right{.axes={255,128,128,128}};
    madi::EXPECT!(r.cursor==1 && route(right) && r.cursor==2);
    madi::EXPECT!(route(right) && r.cursor==2);
    madi::EXPECT!(route({}) && route(right) && r.cursor==0);
    madi::EXPECT!(route({.released=4096}) && r.overlay==sim::phase::playing);
    a.world.result.bonus=15;
    input_packet down{.axes={128,255,128,128}};
    madi::EXPECT!(route({.pressed=1,.axes=down.axes}) && r.overlay==sim::phase::infuser_select);
    madi::EXPECT!(route(down) && r.cursor==0);
    madi::EXPECT!(route({}) && route(down) && route(down) && r.cursor==1);
    madi::EXPECT!(route({.pressed=8192,.released=8192}) && r.overlay==sim::phase::playing);
    madi::EXPECT!(link.queued.kind==sim::action::none && a.world.flow==sim::phase::playing);
    a.world.flow=sim::phase::help;
    madi::EXPECT!(route({.pressed=16384}) && link.queued.kind==sim::action::help);
}
[[=madi::Suite{"coop","shared decisions target one visible card or retry"}]]
void shared_cards() {
    using namespace mojo;
    using enum sim::phase;
    using act=sim::action;
    sim::board b{};
    online::pose s{};s.level=&b;
    std::array<online::intent,2> controls{};
    auto start=[&](sim::phase f) {
        auto w=sim::start(b);w.flow=f;w.mods.award=16;w.energy.spent=w.energy.limit-100;
        s.begin(w,3);
    };
    auto run=[&](act guest,act host=act::none) {
        s.pending[1]={s.generation,guest};s.pending[0]={s.generation,host};
        online::game::step(s,controls,1);
        return s.world;
    };
    start(world_hold);madi::EXPECT!(run(act::world).flow==world_skip);
    start(stage_hold);madi::EXPECT!(run(act::stage_card).flow==approach);
    start(help);madi::EXPECT!(run(act::help).flow==playing);
    start(world_complete);
    madi::EXPECT!(run(act::complete,act::complete).mods.elapsed==200);
    madi::EXPECT!(run(act::complete).flow==world_complete);
    madi::EXPECT!(run(act::award).flow==opening);
    start(world_complete);
    for(unsigned i=0;i<400;++i) online::game::step(s,controls,i);
    madi::EXPECT!(s.world.flow==opening);
    start(confirm);
    madi::EXPECT!(run(act::quit).flow==confirm);
    madi::EXPECT!(run(act::retry).flow==retry_close);
    start(playing);
    madi::EXPECT!(run(act::restart).flow==playing);
    madi::EXPECT!(run(act::end_run).flow==playing);
    madi::EXPECT!(run(act::none,act::restart).flow==retry_close);
    start(playing);
    s.pending[1]={s.generation,act::equip,3};
    online::game::step(s,controls,1);
    madi::EXPECT!(!s.view(1).selected);
    auto unlocked=sim::start(b);unlocked.mods.bonus=sim::ball_flag(3);
    s.begin(unlocked,3);
    s.pending[1]={s.generation,act::equip,3};
    online::game::step(s,controls,1);
    madi::EXPECT!(s.view(1).selected==3 && !s.view(0).selected);
    start(stage_hold);
    s.pending[1]={s.generation+1,act::stage_card};
    online::game::step(s,controls,1);
    madi::EXPECT!(s.world.flow==stage_hold && s.pending[1].kind==act::none);
}
[[=madi::Suite{"menus", "Only queued audio starts the infuser cooldown"}]]
void cue_submission() {
    using session = mojo::live::audio_session;
    for (auto error : {rio::error::busy, rio::error::full}) {
        auto dropped = session::submitted(rio::fail(error));
        madi::EXPECT!(dropped && !*dropped);
    }
    auto duplicate = session::submitted(rio::u64{0});
    auto accepted = session::submitted(rio::u64{1});
    madi::EXPECT!(duplicate && !*duplicate && accepted && *accepted);
    madi::EXPECT!(!session::submitted(rio::fail(rio::error::missing)));
}
[[=madi::Suite{"menus", "Background failure waits for pause and leaves gameplay input intact"}]]
void save_notice() {
    mojo::live::menu menu{};
    mojo::sim::World world{};
    mojo::save::service files{{}};
    menu.background_error = true;
    auto p = menu.filter({16384, 16384}, world, files);
    madi::EXPECT!(p.pressed == 16384 && menu.visible == mojo::live::page::closed);
    world.flow = mojo::sim::phase::paused;
    menu.filter({}, world, files);
    madi::EXPECT!(menu.visible == mojo::live::page::notice && !menu.background_error);
    menu.filter({16384, 16384}, world, files);
    menu.filter({}, world, files);
    madi::EXPECT!(menu.visible == mojo::live::page::closed);
}
[[=madi::Suite{"menus","Golf award invalidates an armed standings press"}]]
void award_page() {
    using namespace mojo;
    sim::World w{};w.flow=sim::phase::golf_finish;w.goal.stage=campaign::boards-1;
    live::menu ui{};
    auto standings=live::page_id(w,ui);
    w.selection=1;
    madi::EXPECT!(standings!=live::page_id(w,ui));
    w.flow=sim::phase::paused;
    auto pause=live::page_id(w,ui);
    w.selection=2;
    madi::EXPECT!(pause==live::page_id(w,ui));
}
[[=madi::Suite{"menus","Fast file jobs keep the current page until the actual result"}]]
void file_feedback() {
    using namespace mojo;
    using enum live::page;
    struct worker {
        bool ready{},failed{};
        bool submit(const save::request &) {return true;}
        bool poll(save::reply &r) {
            if(!std::exchange(ready,false)) return false;
            if(failed) r.error=std::make_error_code(std::errc::io_error);
            return true;
        }
    } files;
    live::menu menu{};
    live::background_saves saves{};
    menu.op=save::action::write;
    menu.visible=slots;
    menu.request(files,menu.op);
    madi::EXPECT!(menu.visible==busy && menu.displayed()==slots);
    files.ready=true;
    menu.pump(files,saves,.016f);
    madi::EXPECT!(menu.displayed()==notice && menu.notice=="SAVED");
    menu.visible=confirm;
    menu.request(files,menu.op,true);
    menu.pump(files,saves,.2f);
    madi::EXPECT!(menu.displayed()==confirm);
    menu.pump(files,saves,.06f);
    madi::EXPECT!(menu.displayed()==busy);
    files.ready=files.failed=true;
    menu.pump(files,saves,.01f);
    madi::EXPECT!(menu.displayed()==notice && menu.notice=="FILE ERROR");
    files.failed=false;
    for(auto page:{options}) {
        menu.visible=page;menu.op=save::action::settings;
        menu.request(files,menu.op);
        madi::EXPECT!(menu.displayed()==page);
        files.ready=true;
        menu.pump(files,saves,.01f);
        madi::EXPECT!(menu.displayed()==closed);
    }
    menu.room.show(live::lobby::host);
    menu.op=save::action::scan;menu.target=save::action::load;
    menu.request(files,menu.op);
    madi::EXPECT!(!menu.show_lobby() && menu.displayed()==closed);
    files.ready=true;
    menu.pump(files,saves,.01f);
    madi::EXPECT!(menu.show_lobby() && menu.displayed()==slots);
}
[[=madi::Suite{"menus","Foreground files wait for background completion and retain their own reply"}]]
void foreground_storage() {
    using namespace mojo;
    struct worker {
        std::optional<save::request> active{};
        bool submit(save::request job) {
            if(active) return false;
            active=job;return true;
        }
        bool poll(save::reply &r) {
            if(!active) return false;
            if(active->op==save::action::scan) r.occupied=7;
            active.reset();return true;
        }
    } files;
    live::menu ui{};
    live::background_saves saves{};
    saves.pending[saves.checkpoint]=save::request{save::action::autosave};
    saves.pending[saves.rankings]=save::request{save::action::write_times};
    saves.publish(files);
    ui.op=save::action::scan;ui.target=save::action::load;
    ui.request(files,ui.op);
    madi::EXPECT!(ui.deferred && ui.visible==live::page::busy);
    ui.pump(files,saves);
    madi::REQUIRE!(files.active && files.active->op==save::action::scan && !saves.publishing);
    ui.pump(files,saves);
    madi::EXPECT!(ui.visible==live::page::slots && ui.occupied==7 && saves.publishing);
    ui.request(files,save::action::scan);
    ui.dismiss_online();
    ui.pump(files,saves);
    madi::EXPECT!(!files.active && !ui.deferred && !ui.discard_reply && !saves.busy());
    saves.pending[saves.checkpoint]=save::request{save::action::autosave};
    saves.publish(files);
    ui.slot=3;ui.progress.stage=6;
    ui.request(files,save::action::write,true);
    ui.dismiss_online();
    ui.slot=1;ui.progress.stage=7;
    ui.pump(files,saves);
    madi::REQUIRE!(files.active && files.active->op==save::action::write);
    madi::EXPECT!(files.active->slot==3 && files.active->progress.stage==6 && files.active->overwrite);
    ui.pump(files,saves);
    madi::EXPECT!(!files.active && ui.visible==live::page::closed && !ui.discard_reply);
    // A visit without edits must leave an unreadable file untouched.
    ui.open_options();ui.close_options();ui.pump(files,saves);
    madi::EXPECT!(!files.active && !saves.busy());
    ui.open_options();ui.prefs.music=3;ui.close_options();ui.pump(files,saves);
    madi::REQUIRE!(files.active && files.active->options.music==3);
    ui.open_options();ui.prefs.music=8;
    ui.settings.pending.aspect=save::ratio::ultra;
    ui.settings.transition=live::change::confirm;
    ui.dismiss_online();
    madi::EXPECT!(ui.settings.transition==live::change::revert && !ui.dirty_display());
    ui.pump(files,saves);
    madi::REQUIRE!(files.active && files.active->op==save::action::settings);
    madi::EXPECT!(files.active->options.music==8 && files.active->options.aspect==save::ratio::automatic);
    ui.pump(files,saves);
    madi::EXPECT!(!saves.busy() && saves.saved==ui.prefs);
}
[[=madi::Suite{"menus", "Busy storage retains the latest checkpoint and pending best times"}]]
void busy_storage() {
    struct worker {
        bool ready{};
        mojo::save::request received{};
        bool submit(const mojo::save::request &job) {
            if (!ready) return false;
            received = job;
            return true;
        }
    } files;
    using namespace mojo::save;
    mojo::live::background_saves saves;
    saves.pending[saves.checkpoint] = request{action::autosave};
    saves.pending[saves.rankings] = request{action::write_times};
    saves.publish(files);
    madi::EXPECT!(saves.busy() && !saves.publishing && saves.pending[saves.checkpoint] && saves.pending[saves.rankings]);
    saves.pending[saves.checkpoint]->progress.stage = 7;
    files.ready = true;
    saves.publish(files);
    saves.publish(files);
    madi::EXPECT!(saves.publishing && !saves.pending[saves.checkpoint] && saves.pending[saves.rankings]);
    madi::EXPECT!(files.received.op == action::autosave && files.received.progress.stage == 7);
    saves.publishing = false;
    saves.publish(files);
    madi::EXPECT!(saves.publishing && files.received.op == action::write_times && !saves.pending[saves.rankings]);
}
[[=madi::Suite{"menus", "Preview scene names round trip and use CLI spelling"}]]
void scene_names() {
    using namespace mojo::render;
    for (auto entry : preview_entries)
        madi::EXPECT!(parse_preview_scene(entry.name) == entry.mode);
    madi::EXPECT!(parse_preview_scene("infuser-select") == preview_scene::infuser_select);
    madi::EXPECT!(!parse_preview_scene("infuser_select") && !parse_preview_scene(""));
}
[[=madi::Suite{"menus", "Pause options discard Start held at title entry"}]]
void pause_options() {
    mojo::live::menu menu{};
    menu.opening_start = true;
    mojo::sim::World world{};
    world.flow = mojo::sim::phase::paused;
    world.selection = 4;
    mojo::save::service files{ {} };
    menu.filter({0, 0, 16384}, world, files);
    madi::EXPECT!(menu.visible == mojo::live::page::options && !menu.opening_start);
}

[[=madi::Suite{"menus", "Closing a page consumes its button until physical release"}]] void consume() {
    using enum mojo::sim::phase;
    using mojo::live::page;
    mojo::live::input_gate gate{};
    constexpr unsigned cross=16384;
    auto route = [&](auto scene,auto page,unsigned held,bool debug=false) {
        return gate.route({held,held & ~gate.physical,gate.physical & ~held},{scene,page},debug);
    };
    madi::EXPECT!(route(game_complete,page::closed,cross).pressed==cross);
    madi::EXPECT!(!route(title,page::closed,cross).held);
    madi::EXPECT!(!route(title,page::closed,0).released);
    madi::EXPECT!(route(title,page::closed,cross).pressed==cross);
    madi::EXPECT!(!route(title,page::slots,cross).held);
    route(help,page::closed,0);
    madi::EXPECT!(route(help,page::closed,cross).pressed==cross);
    madi::EXPECT!(route(playing,page::closed,cross|32).pressed==32);
    madi::EXPECT!(route(playing,page::closed,cross|32).held==32);
    route(playing,page::closed,cross,true);
    madi::EXPECT!(!route(playing,page::closed,cross).held);
}

[[=madi::Suite{"menus","Viewport proportions, native HUD and independent scene scaling"}]]
void viewports() {
    using namespace mojo;
    for(auto size:{L"480p",L"720p",L"1080p",L"1200p",L"1440p",L"ultrawide",L"4k",L"odd"}) {
        auto [w,h]=*render::lobby_size(size);
        for(unsigned i=0;i<5;++i) {
            auto v=render::layout_for(w,h,{.aspect=save::ratio(i)});
            float ratios[]{float(w)/h,4.f/3,16.f/9,16.f/10,21.f/9};
            // Keep the PS2 camera's separate axis scales. Aspect correction
            // must preserve the same projected proportions at every output size.
            madi::EXPECT!(std::abs(v.world[0]-1.5f*v.hud[0])<.00001f);
            madi::EXPECT!(std::abs(v.world[1]-2.8f*v.hud[1])<.00001f);
            float projected_x=float(w)*1.5f*v.world[0];
            float projected_y=float(h)*2.8f*v.world[1];
            float original_ratio=3.f/7.84f;
            madi::EXPECT!(std::abs(projected_x/projected_y-original_ratio)<.0001f);
            madi::EXPECT!(std::abs(w*v.hud[0]/(h*v.hud[1])-4.f/3)<.0001f);
            madi::EXPECT!(std::abs(w*v.content[0]/(h*v.content[1])-ratios[i])<.0001f);
            madi::EXPECT!(v.scene.w==w && v.scene.h==h && std::ranges::max(v.content)==1);
            auto scaled=render::layout_for(w,h,{.width=w/2,.height=h/2,.aspect=save::ratio(i)});
            auto ssaa=render::layout_for(w,h,{},save::antialias::ssaa);
            auto native=render::layout_for(w,h,{});
            madi::EXPECT!(ssaa.scene.w==2*w && ssaa.scene.h==2*h && ssaa.hud==native.hud &&
                          ssaa.world==native.world && ssaa.content==native.content);
            madi::EXPECT!(scaled.scene.w==w/2 && scaled.scene.h==h/2 && scaled.hud==v.hud);
        }
    }
}
[[=madi::Suite{"menus","Native options share hit regions across tab and device changes without allocation"}]]
void options_layout() {
    using namespace mojo;
    live::menu menu{};
    debug::selector draw;
    unsigned w{},h{};
    std::vector<std::byte> pixels;
    madi::REQUIRE!(draw.atlas(w,h,pixels));
    pc::interface hits;
    menu.open_options();
    rio::wasapi::endpoints list{};
    list.list.resize(2);
    list.list[0].key=rio::wasapi::identify_endpoint(L"α");
    list.list[1].key=rio::wasapi::identify_endpoint(L"β");
    for(unsigned i=0;i<2;++i) std::ranges::copy(L"Écouteurs",list.list[i].name.begin());
    auto &s=menu.settings;
    madi::EXPECT!(s.devices(list) && s.outputs[0].label!=s.outputs[1].label && !s.devices(list));
    menu.prefs.endpoint=list.list[1].key;
    std::swap(list.list[0],list.list[1]);
    madi::EXPECT!(s.devices(list) && s.device_index(menu.prefs.endpoint)==1);
    bool valid=true;
    auto audit=madi::bench::count([&] {
        for(auto size:{L"480p",L"720p",L"1080p",L"1200p",L"1440p",L"ultrawide",L"4k",L"odd"}) {
            auto [width,height]=*render::lobby_size(size);
            float top{};
            for(unsigned page=0;page<5;++page) {
                menu.category(page);
                s.transition=page==4?live::change::confirm:live::change::none;
                hits.begin(s.revision,width,height,1,1);
                draw.commands.clear();draw.panels.clear();
                draw.storage->vertices.clear();draw.storage->indices.clear();
                mojo::ui::draw_options(draw,menu,width,height,.2f,&hits);
                valid &= draw.visible() && draw.windows().size()==1 && hits.items.size()>=2;
                auto p=draw.windows().front();
                if(!page) top=p.y;
                valid &= std::abs(p.x*2+p.width-width)<=1 && p.y+p.height<=height;
                valid &= page==4?std::abs(p.y*2+p.height-height)<=1:p.y==top;
                for(auto &rect:hits.items) {
                    valid &= hits.hit(rect.x+rect.width/2,rect.y+rect.height/2)==rect.item;
                    if(page==0 && rect.item.op!=pc::command::tab) valid &= rect.item.row!=1;
                }
                if(page>2) continue;
                if(page==0) menu.option=3;
                valid &= menu.open_list();
                if(page==2) s.label_image=5;
                hits.begin(s.revision,width,height,1,1);
                draw.commands.clear();draw.panels.clear();
                draw.storage->vertices.clear();draw.storage->indices.clear();
                mojo::ui::draw_options(draw,menu,width,height,.2f,&hits);
                unsigned track=s.list.count>s.list.visible()?1:0;
                valid &= hits.items.size()==s.list.visible()+track+1 && hits.hit(0,0)==pc::target{pc::command::dismiss};
                for(auto &rect:std::span(hits.items).subspan(s.list.visible(),track))
                    valid &= hits.hit(rect.x+rect.width/2,rect.y+rect.height/2)==rect.item;
                for(auto &rect:std::span(hits.items).first(s.list.visible())) {
                    valid &= rect.item.op==pc::command::pick && rect.y>=0 && rect.y+rect.height<=448;
                    valid &= hits.hit(rect.x+rect.width/2,rect.y+rect.height/2)==rect.item;
                }
                if(page==2) valid &= draw.commands.back().image==5 && draw.commands.back().count==24;
            }
        }
    });
    madi::REQUIRE!(audit && !audit->allocations && valid);
    s.transition={};
    menu.room.local_menu=true;
    menu.category(3);menu.adjust(pc::right);
    madi::EXPECT!(menu.rows()==3 && menu.prefs.sensitivity==11 && menu.prefs.stage_help==1);
}
[[=madi::Suite{"menus","Dropdown browsing isolates settings, skips disabled sizes and survives device changes"}]]
void dropdowns() {
    using namespace mojo;
    live::menu menu{};
    save::service files{{}};
    auto press=[&](unsigned key) {menu.filter({.pressed=key},{},files);};
    auto &s=menu.settings;
    menu.open_options();
    nangong::window::monitor_info m{};
    m.desktop.width=m.work_width=1920;m.desktop.height=m.work_height=1080;m.frame={16,40};
    s.displays.refresh(m);
    press(pc::down);
    madi::EXPECT!(menu.option==2);
    press(pc::up);
    madi::EXPECT!(menu.option==0);
    menu.option=1;
    press(pc::accept);press(pc::right);
    madi::EXPECT!(!s.list && !menu.dirty_display());
    menu.option=0;
    press(pc::accept);press(pc::down);
    madi::EXPECT!(s.list && s.list.cursor==1 && !menu.dirty_display());
    press(pc::accept);
    madi::EXPECT!(!s.list && s.pending.mode==save::window_mode::windowed && menu.dirty_display());
    press(pc::down);press(pc::accept);
    madi::REQUIRE!(s.list && s.list.count>5);
    auto size=s.pending;
    press(pc::up);
    madi::EXPECT!(s.pending==size);
    press(pc::accept);
    madi::EXPECT!(s.pending!=size && s.displays.supports(s.pending));
    menu.option=3;
    menu.prefs.framerate=save::limit(60);
    press(pc::accept);
    for(unsigned i=0;i<std::size(save::rates);++i) {
        press(pc::down);
        madi::EXPECT!(s.list.cursor>=s.list.first && s.list.cursor<s.list.first+s.list.visible());
        madi::EXPECT!(menu.prefs.framerate==save::limit(60));
    }
    press(pc::down);press(pc::right);
    madi::EXPECT!(s.list.cursor==s.list.count-1 && s.list.first==s.list.count-s.list.visible());
    press(pc::back);
    madi::EXPECT!(!s.list && menu.visible==live::page::options && menu.prefs.framerate==save::limit(60));
    press(pc::accept);press(pc::down);press(pc::accept);
    madi::EXPECT!(menu.prefs.framerate==save::limit(75));
    menu.category(1);
    press(pc::left);press(pc::up);
    madi::EXPECT!(s.list && !s.list.cursor && !s.list.first);
    press(pc::down);press(pc::down);
    madi::EXPECT!(s.list.cursor==2 && menu.prefs.aa==save::antialias::off);
    press(pc::accept);
    madi::EXPECT!(menu.prefs.aa==save::antialias::ssaa);
    menu.adjust(pc::right);
    madi::EXPECT!(menu.prefs.aa==save::antialias::off);
    menu.adjust(pc::left);
    madi::EXPECT!(menu.prefs.aa==save::antialias::ssaa);
    s.hybrid_available=true;
    press(pc::accept);press(pc::down);press(pc::accept);
    madi::EXPECT!(menu.prefs.aa==save::antialias::hybrid);
    menu.category(2);
    rio::wasapi::endpoints list{};
    list.list.push_back({{12,34}});
    s.devices(list);
    press(pc::accept);press(pc::down);
    madi::EXPECT!(s.list && s.list.cursor==1);
    press(pc::accept);
    madi::EXPECT!(menu.prefs.endpoint==list.list[0].key);
    press(pc::accept);
    list.list.clear();
    madi::EXPECT!(s.devices(list) && !s.list && menu.prefs.endpoint==rio::wasapi::endpoint_key{12,34});
    press(pc::accept);
    madi::EXPECT!(s.list.count==1 && !s.list.cursor);
    press(pc::zoom_out);
    madi::EXPECT!(!s.list && s.tab==save::category::gameplay);
}

[[=madi::Suite{"menus","empty dropdown, full thumb and bounded endpoint names"}]]
void control_bounds() {
    using namespace mojo;
    live::dropdown empty{};
    empty.scroll(1.f);
    madi::EXPECT!(!empty.first && !empty.cursor);
    pc::interface ui{};
    ui.begin(1,640,448,1,1);
    ui.add(0,0,20,80,pc::command::scrollbar,0,false,0,1);
    ui.pointer(5,10,1,0,1000);
    madi::EXPECT!(ui.drag && ui.fraction==0);
    live::option_state options{};
    rio::wasapi::endpoints endpoints{};
    endpoints.list.resize(endpoints.list.capacity());
    for(auto &item:endpoints.list) item.name.fill(L'x');
    madi::REQUIRE!(options.devices(endpoints));
    madi::EXPECT!(options.outputs.size()==options.outputs.capacity());
    madi::EXPECT!(std::wstring_view(options.outputs.back().label.data()).size()==133);
    madi::EXPECT!(!options.devices(endpoints));
}
[[=madi::Suite{"menus","Scrollbar captures the grab offset across redraws without changing the selected rate"}]]
void scrollbar_drag() {
    using namespace mojo;
    auto input=std::make_unique<live::input>(false);
    live::input_gate gate{};
    live::menu menu{};
    sim::World world{};
    world.flow=sim::phase::paused;
    save::service files{{}};
    unsigned time=10;
    auto sample=[&] {
        auto packet=live::sample(*input,gate,menu,world,++time,false);
        menu.filter(packet,world,files);
    };
    menu.open_options();
    menu.option=3;
    menu.prefs.framerate=save::limit(144);
    madi::REQUIRE!(menu.open_list());
    auto &list=menu.settings.list;
    auto &layout=input->layout;
    debug::selector draw;
    unsigned w{},h{};
    std::vector<std::byte> pixels;
    madi::REQUIRE!(draw.atlas(w,h,pixels));
    constexpr int width=1365,height=767;
    auto redraw=[&] {
        live::begin_layout(layout,world,menu,width,height,1,1);
        draw.commands.clear();draw.panels.clear();
        draw.storage->vertices.clear();draw.storage->indices.clear();
        mojo::ui::draw_options(draw,menu,width,height,.2f,&layout);
    };
    redraw();
    auto track=layout.items[list.visible()];
    madi::REQUIRE!(track.item.op==pc::command::scrollbar);
    int x=int((track.x+track.width/2)*width/640);
    int y=int((track.y+track.height*(track.thumb_offset+.1f*track.thumb_size))*height/448);
    auto point=[&](int px,int py,unsigned event) {
        layout.pointer(px,py,event,time,1000);
        sample();
    };
    auto first=list.first;
    point(x,y,1);
    madi::REQUIRE!(layout.drag && list.first==first && list.cursor==list.selected);
    redraw();
    point(x,y+2,0);
    redraw();
    madi::EXPECT!(list.first==first && layout.items[list.visible()].thumb_offset>track.thumb_offset);
    point(x-80,y+int(std::round(2*track.height*height/(448*list.count))),0);
    madi::EXPECT!(list.first==first+2);
    redraw();
    point(-100,height+20,0);
    madi::EXPECT!(list.first==list.count-list.visible() && layout.drag);
    point(x,-10,2);
    madi::EXPECT!(!layout.drag && list && !list.first && menu.prefs.framerate==save::limit(144));
    redraw();
    input->scrolling=1200;
    for(unsigned i=0;i<10;++i) sample();
    madi::EXPECT!(!list.cursor && !list.first);
    input->scrolling=-1200;
    for(unsigned i=0;i<10;++i) sample();
    input->scrolling=-1200;
    for(unsigned i=0;i<10;++i) sample();
    madi::EXPECT!(list.cursor+1==list.count && list.first==list.count-list.visible());
    redraw();
    point(x,int(track.y*height/448)+1,1);
    madi::EXPECT!(layout.drag && !list.first);
    menu.category(1);
    redraw();
    madi::EXPECT!(!layout.drag && !layout.changed && !list);
    point(x,y,2);
    madi::EXPECT!(!list && menu.prefs.framerate==save::limit(144) && menu.prefs.aa==save::antialias::off);
}

[[=madi::Suite{"menus","Display candidates, recovery and bounded slider capture"}]]
void display_controls() {
    using namespace mojo;
    live::menu menu{};
    menu.open_options();
    nangong::window::monitor_info m{};
    m.desktop.width=1920;m.desktop.height=1080;m.desktop.hz=165;
    m.work_width=1920;m.work_height=1040;m.frame={16,40};
    auto &s=menu.settings;
    s.displays.refresh(m);
    madi::EXPECT!(s.displays.hz==165 && s.displays.supports({}));
    menu.adjust(pc::right);
    madi::EXPECT!(menu.dirty_display() && s.pending.height<=1000 && menu.prefs.width==0);
    auto applied=s.pending;
    s.transition=live::change::presenting;s.seconds=15;
    madi::EXPECT!(!s.presented(false) && s.transition==live::change::presenting);
    madi::EXPECT!(s.presented(true) && s.transition==live::change::confirm);
    s.elapse(14.9f,true,menu.prefs.display());
    madi::EXPECT!(menu.dirty_display() && s.transition==live::change::confirm);
    s.elapse(.2f,true,menu.prefs.display());
    madi::EXPECT!(s.transition==live::change::revert && !menu.dirty_display());
    s.pending=applied;s.transition=live::change::confirm;
    s.elapse(.01f,false,menu.prefs.display());
    madi::EXPECT!(s.transition==live::change::revert && !menu.dirty_display());
    s.pending=applied;s.transition=live::change::confirm;
    save::service files{{}};
    menu.filter({.pressed=pc::accept},{},files);
    madi::EXPECT!(menu.prefs.display()==applied && menu.publish_options);
    m.desktop.width=m.work_width=800;m.desktop.height=m.work_height=600;
    s.displays.refresh(m);
    madi::EXPECT!(!s.displays.supports(applied) && s.displays.supports({}));
    pc::interface mouse{};
    mouse.begin(1,640,448,1,1);mouse.add(100,50,200,40,pc::command::slider,1);
    mouse.pointer(150,60,1,0,1000);
    madi::EXPECT!(mouse.drag && mouse.fraction==.25f);
    mouse.pointer(510,90,2,1,1000);
    madi::EXPECT!(!mouse.drag && mouse.changed && mouse.changed->row==1 && mouse.fraction==1);
    mouse.begin(2,640,448,1,1);
    madi::EXPECT!(!mouse.changed);
}

[[=madi::Suite{"menus", "Options order, boundaries, preview cues and storage"}]] void options() {
    mojo::live::menu menu{};
    menu.open_options();menu.category(2);menu.option=1;
    menu.adjust(32);
    madi::EXPECT!(menu.prefs.effects==10);
    menu.adjust(128);
    madi::EXPECT!(menu.prefs.effects==9 && menu.cue==3501);
    menu.preview_delay=0;menu.adjust(64);
    menu.adjust(32);
    madi::EXPECT!(menu.prefs.music==6 && menu.cue==3568);
    for (unsigned i = 0; i < 12; ++i)
        menu.adjust(128);
    madi::EXPECT!(menu.prefs.music==0 && menu.prefs.spatial_audio);
    menu.adjust(64);
    menu.adjust(32);
    madi::EXPECT!(!menu.prefs.spatial_audio);
    menu.adjust(64);menu.adjust(32);
    menu.category(3);menu.adjust(32);menu.adjust(64);menu.adjust(32);
    madi::EXPECT!(!menu.prefs.vibration && !menu.prefs.stage_help && menu.prefs.autosave);
    menu.adjust(16);menu.adjust(16);
    madi::EXPECT!(menu.option==0);
    for(unsigned i=0;i<7;++i) menu.adjust(64);
    madi::EXPECT!(menu.option==5);
    menu.category(3);
    menu.room.local_menu=true;
    madi::EXPECT!(menu.rows()==3);
    menu.adjust(0,1);
    madi::EXPECT!(menu.prefs.sensitivity==20);
    menu.occupied = 1u << mojo::save::slots;
    menu.op = mojo::save::action::load;
    madi::EXPECT!(menu.slot_count()==7);
    menu.op = mojo::save::action::write;
    madi::EXPECT!(menu.slot_count()==6);
}

[[=madi::Suite{"menus", "Insert selector uses game color bits and blocks jumps during saves"}]] void selector() {
    mojo::debug::selector ui;
    unsigned w{}, h{};
    std::vector<std::byte> pixels;
    madi::REQUIRE!(ui.atlas(w,h,pixels));
    bool open = true;
    unsigned mask = 0, balls = 0, skin = 0;
    auto point = [&](int x, int y, bool down, bool busy) {
        auto choice = ui.update(open, 1280, 720, 1.f/60, x, y, down, 0, mask, balls, skin, busy, false, {});
        mask = choice.bonus;
        balls = choice.balls;
        skin = choice.ball_skin;
        return choice;
    };
    auto click = [&](int x, int y, bool busy = false) {
        point(x,y,false,busy);
        point(x,y,true,busy);
        return point(x,y,false,busy);
    };
    point(0,0,false,false);
    point(0,0,false,false);
    madi::REQUIRE!(ui.windows().size() == 1);
    const auto panel = ui.windows().front();
    int left = int(panel.x), top = int(panel.y);
    for (unsigned i = 0; i < 4; ++i) {
        // The glass menu's infuser chips share one row (1280x720, first placement).
        int x = left + 70 + int(i) * 84, y = top + 299;
        click(x,y);
        madi::EXPECT!(mask==mojo::sim::bonus_bit_for(i));
        click(x,y);
        madi::EXPECT!(mask==0);
    }
    // The space below the close button must not activate the next-world arrow.
    click(left + 349, top + 60);
    auto disabled = click(left + 280, top + 154,true);
    madi::EXPECT!(open && !disabled.jump);
    auto jump = click(left + 280, top + 154);
    madi::EXPECT!(!open && jump.jump && jump.stage==10);
    open = true;
    click(left + 44, top + 80);
    auto golf = click(left + 336, top + 192);
    madi::EXPECT!(!open && golf.jump && golf.stage + 1 == mojo::campaign::boards);
    madi::EXPECT!(ui.mesh().empty());
}

[[=madi::Suite{"menus", "Display owns VSync and FPS while Debug remains read-only"}]]
void presentation() {
    using namespace mojo;
    live::menu menu{};
    menu.open_options();
    menu.option = 4;
    menu.adjust(pc::right);
    menu.option = 5;
    menu.adjust(pc::right);
    menu.close_options();
    madi::REQUIRE!(menu.publish_options && !menu.prefs.vsync && menu.prefs.fps);
    menu.publish_options = false;
    debug::selector ui;
    unsigned w{}, h{};
    std::vector<std::byte> pixels;
    madi::REQUIRE!(ui.atlas(w,h,pixels));
    bool open = true;
    auto point = [&](int x, int y, bool down) {
        return ui.update(open, 1280, 900, 1.f/60, x, y, down, 0, 0, 0, 0, false, false, menu.prefs);
    };
    point(0, 0, false);
    madi::REQUIRE!(ui.windows().size() == 1);
    auto panel = ui.windows().front();
    madi::EXPECT!(panel.height < 520 && panel.y * 2 + panel.height == 900);
    int right = int(panel.x + panel.width);
    for (int y : {504, 538}) {
        point(right - 54, int(panel.y) + y, true);
        auto choice = point(right - 54, int(panel.y) + y, false);
        madi::EXPECT!(open && !choice.jump && !choice.auto_win && !choice.balls);
    }
    point(right - 37, int(panel.y) + 36, true);
    point(right - 37, int(panel.y) + 36, false);
    madi::EXPECT!(!open && !menu.prefs.vsync && menu.prefs.fps && !menu.publish_options);
    open = true;
    ui.restricted = true;
    point(0, 0, false);
    madi::EXPECT!(!open && ui.windows().empty() && ui.visible());
}

[[=madi::Suite{"input", "Insert cannot interrupt online play or reopen Debug on held-key disconnect"}]]
void online_insert() {
    using namespace mojo;
    auto controls = std::make_unique<live::input>(false);
    auto key = [&](int down) {
        controls->receive({.time=17, .type=nangong::input_kind::key, .x=down, .usage=0x2d});
    };
    key(1);
    key(0);
    madi::REQUIRE!(controls->debug);
    controls->enable_debug(false);
    controls->reset_edges = false;
    controls->clicked = true;
    controls->ignore_through = 11;
    key(1);
    madi::EXPECT!(!controls->debug && !controls->reset_edges && controls->clicked && controls->ignore_through==11);
    controls->enable_debug(true);
    key(1);
    madi::EXPECT!(!controls->debug);
    key(0);
    key(1);
    madi::EXPECT!(controls->debug && controls->reset_edges && !controls->clicked);
}

[[=madi::Suite{"menus", "Mailbox pacing falls back to FIFO and uncapped prefers immediate without mailbox"}]]
void presentation_fallbacks() {
    using mojo::live::presentation_mode;
    using enum aria::present_mode;
    madi::EXPECT!(presentation_mode(true, true, true) == mailbox);
    madi::EXPECT!(presentation_mode(true, false, false) == fifo);
    madi::EXPECT!(presentation_mode(true, true, false) == fifo);
    madi::EXPECT!(presentation_mode(false, false, false) == immediate);
    madi::EXPECT!(presentation_mode(false, true, false, false) == mailbox);
    madi::EXPECT!(presentation_mode(false, false, false, false) == fifo);
}

[[=madi::Suite{"menus", "Vblank prediction skips stale periods and ignores phase jitter"}]]
void pacing() {
    hoshino::clock::frame_deadline d;
    madi::EXPECT!(d.advance(100,60'000,60)==1100);
    madi::EXPECT!(d.advance(300,60'000,60)==1100);
    d={};
    std::uint64_t time=10;
    for(unsigned i=0;i<1800;++i) time=d.advance(time,10'000'000,180);
    madi::EXPECT!(time==100'000'010);
    auto next=d.advance(time+700'000,10'000'000,180);
    madi::EXPECT!(next>time+700'000 && next<=time+755'556);
    using hoshino::clock::next_vblank;
    madi::EXPECT!(next_vblank(100, 0, 110, 0) == 0);
    madi::EXPECT!(next_vblank(100, 100, 100, 0) == 200);
    madi::EXPECT!(next_vblank(100, 100, 1'000'000'001, 200) == 1'000'000'100);
    madi::EXPECT!(next_vblank(1000, 100, 125, 0) == 200);
    madi::EXPECT!(next_vblank(101, 100, 175, 200) == 301);
    madi::EXPECT!(next_vblank(99, 100, 175, 200) == 299);
}

[[=madi::Suite{"menus", "FPS resets on switching from uncapped to 180 Hz and excludes skipped presents"}]]
void presentation_rate() {
    mojo::debug::selector ui;
    mojo::save::preferences prefs{};
    prefs.vsync = 0;
    aria::surface_status surface{.mode = aria::present_mode::mailbox, .presents = 90};
    bool open = false;
    auto frame = [&](float dt) {
        ui.update(open, 1280, 720, dt, 0, 0, false, 0, 0, 0, 0, false, false, prefs, &surface);
    };
    frame(.001f);
    madi::EXPECT!(ui.frame_rate() == 0);
    for (unsigned i = 0; i < 300; ++i) {
        ++surface.presents;
        frame(.001f);
    }
    madi::EXPECT!(std::abs(ui.frame_rate() - 1000.f) < .1f);
    prefs.vsync = 1;
    ++surface.presents;
    frame(.001f);
    madi::EXPECT!(ui.frame_rate() == 0);
    for (unsigned i = 0; i < 90; ++i) {
        ++surface.presents;
        frame(1.f / 180);
    }
    madi::EXPECT!(std::abs(ui.frame_rate() - 180.f) < .1f);
    ++surface.presents;
    ui.reset_meter();
    frame(.0001f);
    ++surface.presents;
    frame(1.f/60);
    madi::EXPECT!(ui.frame_rate()==0);
    for(unsigned i=0;i<16;++i) {++surface.presents;frame(1.f/60);}
    madi::EXPECT!(std::abs(ui.frame_rate()-60)<.01f);
    ++surface.presents;
    ++surface.out_of_date;
    frame(.001f);
    madi::EXPECT!(ui.frame_rate() == 0);
    for (unsigned i = 0; i < 300; ++i) frame(.001f);
    madi::EXPECT!(ui.frame_rate() == 0);
}

[[=madi::Suite{"menus", "FPS meter ignores gameplay clicks while debug is closed"}]] void meter() {
    mojo::debug::selector ui;
    mojo::save::preferences prefs{};
    unsigned w{}, h{};
    std::vector<std::byte> pixels;
    madi::REQUIRE!(ui.atlas(w,h,pixels));
    bool open = false;
    auto frame = [&](int x, int y, bool down) {
        ui.update(open, 1280, 720, 1.f/120, x, y, down, 0, 0, 0, 0, false, false, prefs);
        float left = 2;
        for (auto &v : ui.mesh())
            left = std::min(left, v.x);
        return left;
    };
    frame(0, 0, false);
    madi::EXPECT!(!ui.visible());
    prefs.fps = 1;
    frame(0, 0, false);
    for (unsigned i = 0; i < 40; ++i) frame(0, 0, false);
    auto before = frame(0, 0, false);
    madi::EXPECT!(ui.visible() && !open && before > 0); // the meter starts in the right half
    // Press on the meter's top-right corner area and drag it towards the middle.
    frame(1240, 30, false);
    frame(1240, 30, true);
    for (int i = 1; i <= 10; ++i)
        frame(1240 - 40 * i, 30 + 20 * i, true);
    auto after = frame(840, 230, false);
    madi::EXPECT!(after == before);
    prefs.fps = 0;
    frame(840, 230, false);
    madi::EXPECT!(!ui.visible() && ui.mesh().empty());
}
[[=madi::Suite{"input","PC capture, sub-tick motion and focus cancellation"}]]
void mouse_schedules() {
    using namespace mojo;
    auto input=std::make_unique<live::input>(false);
    input->mode=context::play;
    sim::World reference{};
    for(unsigned hz:{60,30,144,180,240,0}) {
        input->raw.gameplay.reset();
        sim::World w{};
        w.pitch=140;w.zoom=1000;
        unsigned next=1,tick=0,time=0;
        bool ok=true;
        auto audit=madi::bench::count([&] {
            for(unsigned frame=1;tick<60;++frame) {
                time=std::min(24000u,hz?frame*24000/hz:time+(frame%3?63:1211));
                while(next*3<=time) {
                    ok &= input->raw.gameplay.push({.time=next*3,.type=nangong::input_kind::mouse,
                        .code=next<=120?1024u:0u,.x=1,.y=next%2?1:-1,.low=1});
                    ++next;
                }
                while((tick+1)*400<=time) {
                    auto p=input->collect(++tick*400,0);
                    sim::camera(w,p);
                }
                auto view=w;
                auto pending=input->pending(time,{});
                sim::mouse_camera(view,pending);
                ok &= pending==input->pending(time,{});
                ok &= std::abs(std::remainder(view.yaw-(next-1)*.1f,360.f))<.002f;
            }
        });
        madi::REQUIRE!(audit && !audit->allocations);
        madi::REQUIRE!(ok);
        if(hz==60) reference=w;
        madi::EXPECT!(w==reference && w.zoom==940 && std::abs(w.yaw-80)<.002f);
        madi::EXPECT!(input->collect(24001,0)==input_packet{});
    }
    auto button=[&](unsigned t,unsigned bits) {
        return input->raw.gameplay.push({.time=t,.type=nangong::input_kind::mouse,.code=bits});
    };
    input->mode=context::play;
    madi::REQUIRE!(button(24010,1));
    madi::EXPECT!(input->collect(24010,0).pressed==pc::boost);
    madi::REQUIRE!(button(24011,1));
    madi::EXPECT!(!input->collect(24011,pc::boost).pressed);
    madi::REQUIRE!(button(24012,2));
    madi::EXPECT!(input->collect(24012,pc::boost).released==pc::boost);
    madi::REQUIRE!(button(24013,2));
    madi::EXPECT!(!input->collect(24013,0).released);
    input->mode=context::swing;
    madi::REQUIRE!(button(25000,1));
    madi::EXPECT!(input->collect(25000,0).axes[1]==255);
    madi::REQUIRE!(button(25010,2));
    madi::EXPECT!(input->collect(25010,0).axes[1]==0);
    madi::EXPECT!(input->collect(25011,0).axes[1]==128);
    madi::REQUIRE!(button(25020,1));
    madi::EXPECT!(input->collect(25020,0).axes[1]==255);
    input->receive({25030,0,nangong::input_kind::focus});
    madi::EXPECT!(input->collect(25030,0).cancel_swing);
    input->receive({25040,0,nangong::input_kind::focus,0,1});
    madi::REQUIRE!(button(25050,2));
    madi::EXPECT!(input->collect(25050,0)==input_packet{});
    input->receive({25060,0,nangong::input_kind::resize});
    madi::REQUIRE!(button(25070,1));
    madi::EXPECT!(input->collect(25070,0)==input_packet{});
}
[[=madi::Suite{"input","logical picking, modal ownership, cancellation and repeats"}]]
void picking() {
    using namespace mojo;
    pc::interface ui{};
    for(auto [w,h]:std::array<std::pair<int,int>,5>{{{640,480},{1920,1080},{3440,1440},{800,800},{2560,1440}}}) {
        float aspect=float(w)/h;
        ui.begin(1,w,h,std::min(1.f,4.f/3/aspect),std::min(1.f,aspect*3/4));
        ui.add(300,200,40,48,pc::command::next,2,true);
        ui.pointer(w/2,h/2,1,100,1000);
        madi::REQUIRE!(ui.hover && ui.hover->row==2 && !ui.take(449,1000));
        madi::EXPECT!(ui.take(450,1000) && !ui.take(529,1000) && ui.take(530,1000));
        ui.pointer(w/2,h/2,2,540,1000);
        madi::EXPECT!(!ui.take(540,1000));
        ui.pointer(w/2,h/2,1,600,1000);
        ui.pointer(0,0,0,601,1000);
        ui.pointer(w/2,h/2,2,602,1000);
        madi::EXPECT!(!ui.take(602,1000));
        ui.pointer(w/2,h/2,1,610,1000);
        ui.begin(2,w,h,1,1);
        ui.add(0,0,640,448);
        ui.pointer(w/2,h/2,2,620,1000);
        madi::EXPECT!(!ui.take(620,1000));
    }
}
[[=madi::Suite{"input","camera projection, wheel, preferences and continuation"}]]
void mouse_camera() {
    using namespace mojo;
    sim::World w{};w.pitch=140;w.zoom=1500;
    input_packet p{};
    pc::motion(p,10,-10,-1,10,false);
    sim::camera(w,p);
    auto basis=effects::view_basis::from(w.yaw,0,w.pitch);
    madi::EXPECT!(w.yaw==1 && w.pitch==139 && basis.depth.x>0 && basis.depth.z>effects::view_basis::from(0,0,140).depth.z);
    madi::EXPECT!(w.zoom==1500);
    p={};pc::motion(p,3600,-10,1,20,true);
    sim::camera(w,p);
    madi::EXPECT!(w.yaw==1 && w.pitch==141 && w.zoom==1499.5f);
    sim::camera(w,{.look_y=8000,.wheel=3000});
    madi::EXPECT!(w.pitch==178 && w.zoom==700);
    sim::camera(w,{.look_y=-8000,.wheel=-3000});
    madi::EXPECT!(w.pitch==112 && w.zoom==1200);
    p.direct=9;p.axes[1]=255;
    p.accumulate({.axes={128,255,128,128},.look_x=250,.wheel=119});
    madi::EXPECT!(p.look_x==72250 && p.wheel==120 && p.direct==9);
    auto next=p.held_only();
    madi::EXPECT!(next.axes[1]==255 && !next.direct && !next.look_x && !next.look_y && !next.wheel);
}
[[=madi::Suite{"input","movie skip latches Enter before a controller is available"}]]
void movie_skip() {
    auto in=std::make_unique<mojo::live::input>(false);
    in->receive({.time=1,.type=nangong::input_kind::key,.x=1,.usage=13});
    in->receive({.time=2,.type=nangong::input_kind::key,.x=0,.usage=13});
    auto skip=in->collect(2,0);
    madi::EXPECT!(skip.pressed==mojo::pc::accept && !skip.held);
    madi::EXPECT!(!in->collect(3,0).pressed && !in->failed);
}
[[=madi::Suite{"input","direct choices, lobby commands and keyboard ownership"}]]
void direct_choices() {
    using namespace mojo;
    using enum pc::command;
    auto in=std::make_unique<live::input>(false);
    live::input_gate gate{};
    live::menu ui{};
    sim::World w{};
    save::service files{{}};
    unsigned time=10;
    auto sample=[&] {return live::sample(*in,gate,ui,w,++time,false);};
    auto target=[&](pc::command op,int row=-1) {
        auto &layout=in->layout;
        layout.begin(live::page_id(w,ui),640,448,1,1);
        layout.add(40,20,160,40,op,row);
        layout.pointer(100,30,1,time,1000);
        layout.pointer(100,30,2,time,1000);
        return sample();
    };
    w.flow=sim::phase::paused;
    for(int row=0;row<7;++row) {
        auto p=target(choose,row);
        madi::EXPECT!(p.direct==row+1 && p.released==pc::accept);
        madi::EXPECT!(sample()==input_packet{});
    }
    w.selection=0;
    ui.filter(target(choose,4),w,files);
    madi::REQUIRE!(ui.visible==live::page::options);
    ui.category(3);
    for(int i=2;i<5;++i) ui.filter(target(next,i),w,files);
    madi::EXPECT!(ui.prefs.sensitivity==11 && ui.prefs.mouse_y && ui.prefs.invert_y);
    ui.category(0);
    ui.filter(target(choose,3),w,files);
    madi::REQUIRE!(ui.settings.list.kind==save::widget::rate);
    ui.filter(target(pick,3),w,files);
    madi::EXPECT!(ui.prefs.framerate==save::limit(60) && !ui.settings.list && ui.option==3);
    ui.filter(target(choose,3),w,files);
    ui.filter(target(dismiss),w,files);
    madi::EXPECT!(ui.visible==live::page::options && !ui.settings.list && ui.prefs.framerate==save::limit(60));
    for(int i=2;i<6;++i) {
        if(i==3) continue;
        ui.filter(target(previous,i),w,files);
        madi::EXPECT!(ui.option==unsigned(i));
    }
    ui.visible=live::page::slots;
    ui.op=save::action::load;
    ui.occupied=1u<<save::slots;
    ui.slot=5;
    sample();
    madi::REQUIRE!(in->raw.gameplay.push({.time=time+1,.type=nangong::input_kind::mouse,.code=1024,.low=-120}));
    ui.filter(sample(),w,files);
    madi::EXPECT!(ui.slot==6 && ui.first_slot==1);
    in->layout.begin(live::page_id(w,ui),640,448,1,1);
    in->layout.add(70,208,500,29,choose,1);
    in->layout.pointer(100,220,0,time,1000);
    ui.filter(sample(),w,files);
    madi::EXPECT!(ui.slot==1 && ui.first_slot==1);
    ui.filter({.pressed=pc::up},w,files);
    madi::EXPECT!(!ui.slot && !ui.first_slot);
    for(int i=0;i<=6;++i) {
        auto p=target(choose,i);
        madi::EXPECT!(p.pressed==pc::accept && ui.slot==unsigned(i));
    }
    ui.visible=live::page::confirm;
    ui.filter(target(dismiss),w,files);
    madi::EXPECT!(ui.visible==live::page::slots);
    ui.visible=live::page::closed;
    w.flow=sim::phase::confirm;
    madi::EXPECT!(target(dismiss).released==pc::ball);
    w.flow=sim::phase::quitting;
    madi::EXPECT!(target(dismiss).pressed==pc::back);
    w.flow=sim::phase::ball_select;
    madi::EXPECT!(target(previous).pressed==pc::left && target(next).pressed==pc::right);
    madi::EXPECT!(target(choose).released==pc::accept && target(dismiss).released==pc::back);
    w.flow=sim::phase::infuser_select;
    for(int i=0;i<4;++i) madi::EXPECT!(target(choose,i).direct==9+i);
    w.flow=sim::phase::title;
    ui.room.screen=live::lobby::join;
    madi::EXPECT!(!target(lobby_action,int(live::choice::paste)).pressed &&
                  ui.room.clicked.kind==live::choice::paste);
    ui.room.screen=live::lobby::playing;
    ui.room.local_menu=true;
    w.flow=sim::phase::playing;
    for(int i=0;i<4;++i) {
        auto p=target(choose,i);
        madi::EXPECT!(ui.room.row==unsigned(i) && p.pressed==pc::accept);
    }
    in->layout.pointer(100,30,1,time,1000);
    in->queue[in->tail++]={time,'S',true};
    madi::EXPECT!(sample().pressed==pc::down && !in->layout.focused);
    in->layout.pointer(100,30,2,time,1000);
    madi::EXPECT!(!sample().pressed);
    ui.room={};
    madi::EXPECT!(sample().axes[1]==128);
    in->queue[in->tail++]={time,'S',false};
    in->queue[in->tail++]={time,'S',true};
    madi::EXPECT!(sample().axes[1]==255);
    w.goal.stage=campaign::count;
    w.golf.paused=1;
    madi::EXPECT!(target(card).pressed==(pc::pause|pc::scorecard));
    ui.filter(target(pc::command::quit),w,files);
    madi::EXPECT!(ui.golf_confirm);
    madi::EXPECT!(!ui.filter(target(dismiss),w,files).pressed && !ui.golf_confirm);
    ui.filter(target(pc::command::quit),w,files);
    madi::EXPECT!(ui.filter(target(choose),w,files).pressed==pc::back && !ui.golf_confirm);
}
[[=madi::Suite{"input","mouse preview reconciles the consumed tick without losing stick interpolation"}]]
void reconcile_camera() {
    using namespace mojo;
    sim::World a{},b{};
    a.yaw=358;a.pitch=135;a.zoom=1000;b=a;
    input_packet tick{.look_x=700,.look_y=300,.wheel=120};
    auto pending=input_packet{.look_x=-100,.look_y=-100,.wheel=-1};
    sim::camera(b,tick);
    live::display_camera(a,b,tick,pending);
    madi::EXPECT!(a.yaw==4 && a.pitch==137 && a.zoom==940.5f && a==b);
    b.yaw+=2;
    live::display_camera(a,b,{},pending);
    madi::EXPECT!(b.yaw-a.yaw==2);
}
[[=madi::Suite{"input","dialogue clicks follow Enter through world completion and its award"}]]
void dialogue_clicks() {
    using namespace mojo;
    auto in=std::make_unique<live::input>(false);
    live::input_gate gate{};
    live::menu ui{};
    sim::board board{};
    auto w=sim::start(board);
    w.flow=sim::phase::world_complete;
    w.mods.award=1;
    sim::TickEvents events{};
    auto click=[&](unsigned time) {
        live::begin_layout(in->layout,w,ui,1920,1080,.75f,1);
        in->layout.pointer(10,540,1,time,1000);
        in->layout.pointer(10,540,2,time+1,1000);
        return live::sample(*in,gate,ui,w,time+1,false);
    };
    sim::step(w,board,click(1),events);
    madi::REQUIRE!(w.flow==sim::phase::world_complete && w.mods.elapsed==200);
    madi::EXPECT!(live::sample(*in,gate,ui,w,3,false)==input_packet{});
    sim::step(w,board,click(4),events);
    madi::REQUIRE!(w.flow==sim::phase::opening);
    auto automatic=w;
    sim::step(automatic,board,{},events);
    sim::step(w,board,click(6),events);
    madi::EXPECT!(w==automatic);
    ui.visible=live::page::confirm;
    madi::EXPECT!(click(8)==input_packet{});
}
[[=madi::Suite{"input","PC orbit keeps a moving marble centered through a full turn"}]]
void orbit_center() {
    using namespace mojo;
    using namespace mojo::sim;
    sim::World w{};
    w.flow=sim::phase::playing;
    sim::point previous{10,30,19},current{60,-20,32},follow{-50,100,22};
    for(float alpha:{0.f,.25f,.5f,.75f,1.f}) {
        auto ball=previous+(current-previous)*alpha;
        auto pivot=live::orbit_target(w,ball,follow,true);
        for(float pitch:{112.f,145.f,178.f}) for(int yaw=0;yaw<360;yaw+=15) {
            auto view=effects::view_basis::from(float(yaw),0,pitch);
            auto screen=view.project(ball,pivot,900);
            madi::EXPECT!(screen.x==0 && screen.y==0 && screen.z==900);
        }
    }
    madi::EXPECT!(live::orbit_target(w,current,follow,false)==follow);
    w.flow=sim::phase::approach;
    madi::EXPECT!(live::orbit_target(w,current,follow,true)==follow);
}
[[=madi::Suite{"coop","prediction handoff preserves unread frames through wrap and backpressure"}]]
void queued_predictions() {
    using namespace mojo::online;
    frame_queue<2> q{};
    frame f{},out{};
    f.count=8;f.suffix[7].world.tick=8;
    madi::REQUIRE!(q.push_one(f));
    f.tick=1;f.count=0;
    madi::REQUIRE!(q.push_one(f));
    f.tick=2;f.count=1;f.suffix[0].world.tick=3;
    madi::EXPECT!(!q.push_one(f));
    madi::REQUIRE!(q.pop(out) && out.count==8 && out.at(8).world.tick==8);
    madi::REQUIRE!(q.push_one(f));
    madi::EXPECT!(q.pop(out) && out.tick==1 && !out.count);
    madi::EXPECT!(q.pop(out) && out.tick==2 && out.count==1 && out.at(1).world.tick==3);
    madi::EXPECT!(!q.pop(out));
}
[[=madi::Suite{"coop","ending prediction restores confirmed effects and preserves title replay"}]]
void corrected_effects() {
    using namespace mojo::render;
    effect_state display{};
    display.star_fx.resize(9);
    effect_history history(display);
    history.begin(display,false).tile=1;
    history.present(display,1);
    display.tile=7;
    display.demo.tick=99;
    auto &confirmed=history.begin(display,false);
    madi::EXPECT!(confirmed.tile==1);
    confirmed.tile=2;
    history.present(display,0);
    madi::EXPECT!(display.tile==2 && display.demo.tick==99);
    history.begin(display,false).tile=3;
    history.present(display,0);
    madi::EXPECT!(display.tile==3 && display.star_fx.size()==9);
}
[[=madi::Suite{"coop","idle pulse baseline fits one frame and active scales round trip exactly"}]]
void pulse_wire() {
    using namespace mojo;
    using layout=sunna::replicated_layout<online::pose>;
    sim::board b{};
    auto w=sim::start(b);
    w.goal.stage=99;
    online::pose s{};s.level=&b;s.begin(w,3);
    online::admission room{};
    room.observe(s,18);
    room.observe(s,24);
    madi::EXPECT!(room.committed.tick==18 && room.committed.stage==99);
    std::array<std::byte,layout::bytes> image{},zero{},decoded{};
    std::array<std::byte,hoshino::delta::sparse_bound(layout::bytes)> delta{};
    layout::save(s,image);
    auto size=hoshino::delta::sparse_encode(zero,image,delta);
    madi::REQUIRE!(size);
    constexpr auto overhead=24+sim::players*sizeof(online::intent);
    madi::EXPECT!(*size+overhead<=sunna::input_message_limit);
    madi::EXPECT!(s.world.pulse==w.pulse);
    w.goal.stage=0;
    for(unsigned i=0;i<w.pulse.scale.size();++i) {
        w.pulse.scale[i]=.8f+float(i)*.003f;
        w.pulse.state[i]=3+i%3;
    }
    w.pulse.scale[0]=-0.f;
    auto next=s;
    next.begin(w,3);
    s=next;
    room.observe(s,25);
    madi::EXPECT!(room.committed.tick==25 && room.committed.stage==0);
    layout::save(s,image);
    size=hoshino::delta::sparse_encode(zero,image,delta);
    madi::REQUIRE!(size);
    madi::REQUIRE!(hoshino::delta::sparse_decode(zero,std::span(delta).first(*size),decoded));
    online::pose received{};
    layout::load(received,decoded);
    auto pose=received;
    madi::EXPECT!(std::memcmp(&pose.world.pulse,&w.pulse,sizeof w.pulse)==0);
}
[[=madi::Suite{"coop","Golf host selection bypasses campaign saves and launches hole one"}]]
void golf_host_start() {
    using namespace mojo;
    using live::choice;
    using live::lobby;
    using online::status;
    struct endpoint {
        std::atomic<status> state{status::connecting};
        std::atomic<bool> finished{};
        bool started{};
        sim::World launched{};
        endpoint(const sim::board &,std::optional<online::invite>,bool) {}
        void cancel() {}
        online::invite offer() {return {};}
        std::string_view error() {return "Host timeout";}
        bool start(const sim::World &w) {launched=w;return started=true;}
    };
    struct clipboard {
        bool copy(std::wstring_view) {return true;}
        std::optional<std::size_t> paste(std::span<wchar_t>) {return {};}
    } clip{};
    sim::board board{};board.stages.resize(campaign::boards);
    live::menu menu{};auto &room=menu.room;room.show(lobby::host);
    auto input=std::make_unique<live::input>(false);
    save::service files{{}};
    live::lobby_controller<endpoint> controller;
    auto press=[&](unsigned key=0) {controller.lobby_input({key,key},menu,*input,clip,board,files,{});};
    press(64);
    madi::REQUIRE!(room.focus.kind==choice::golf && live::lobby_layout(menu).enabled({choice::golf}));
    press(pc::accept);
    madi::REQUIRE!(room.screen==lobby::waiting && room.selected.kind==choice::golf);
    controller.net->state=status::connected;press();
    press(pc::accept);press();
    madi::EXPECT!(room.starting && controller.net->started);
    madi::EXPECT!(controller.net->launched.goal.stage==campaign::count &&
                  controller.net->launched.flow==sim::phase::playing && controller.net->launched.golf.players==2);
}
[[=madi::Suite{"coop","orbit stays local and only world steering crosses the wire"}]]
void local_camera() {
    using namespace mojo;
    using layout=sunna::replicated_layout<online::pose>;
    sim::board b{};
    auto &level=b.stages[0].layout;
    level.yaw=0;level.pitch=140;level.zoom=1000;
    auto w=sim::start(b);
    live::client_camera view{};
    view.enter(w,b);
    input_packet turn{.look_x=9000,.look_y=-1000,.wheel=120};
    view.update(turn,1);
    madi::EXPECT!(view.yaw==90 && view.pitch==130 && view.zoom==940);
    turn.held=turn.pressed=pc::zoom_out;
    turn.axes[2]=0;turn.axes[3]=255;
    madi::EXPECT!(online::resolve(turn,view.yaw,true)==online::controls{});
    online::pose state{};state.level=&b;state.begin(w,3);
    std::array<std::byte,layout::bytes> before{},after{};
    layout::save(state,before);
    auto pose=state;
    view.display(pose.world,b);
    pose.world.selection=5;pose.world.goal.bonus_cursor=2;pose.world.prior=8192;
    pose.world.mods.total_ms=35000;pose.world.mods.world_ms=20000;
    // Personal progression stays local; the replicated Golf round is covered below.
    pose.world.golf_award=3;pose.world.unlocked=1;
    pose.world.result.records[0]=3000;
    pose.world.entry_pitch=115;pose.world.entry_zoom=770;
    pose.world.approach_yaw=45;
    pose.world.follow={900,-40,33};
    pose.world.previous={22,-4,570};
    for(auto &ball:pose.balls) ball.save(pose.world);
    state=pose;
    layout::save(state,after);
    madi::EXPECT!(before==after);
    // The history contains eight 91-byte TickEvents payloads (five local padding bytes each) for each of two players.
    static_assert(layout::bytes==5434);
    static_assert(sizeof(online::intent)==24);
    auto corrected=state.view(0);
    view.display(corrected,b);
    madi::EXPECT!(corrected.yaw==90 && corrected.pitch==130 && corrected.zoom==940);
    auto forward=online::resolve({.axes={128,0,128,128}},view.yaw,true);
    madi::EXPECT!(forward.x>.999f && std::abs(forward.y)<.0001f);
    madi::EXPECT!(forward.held_only()==forward);
    auto old=w;
    old.position.x+=40;
    auto next=old;
    ++next.tick;
    next.position.x+=10;
    view.track(old,next,0,false);
    sim::follow(old,old);
    view.display(next,b);
    madi::EXPECT!(next.follow==old.follow && next.follow!=next.position);
    std::array<online::intent,2> input{};
    input[0]={forward,state.generation};
    online::game::step(state,input,1);
    auto rolled=state.view(0);
    madi::EXPECT!(rolled.velocity.x>0 && std::abs(rolled.velocity.y)<.0001f);
    madi::EXPECT!(!online::game::valid_input({{.x=1,.y=1}}));
    madi::EXPECT!(!online::game::valid_input({{.held=pc::zoom_in}}));
}
[[=madi::Suite{"coop","online Golf snapshots preserve scores and route input by turn"}]]
void online_golf() {
    using namespace mojo;
    sim::board board{};board.stages.resize(campaign::boards);
    auto world=sim::start(board,campaign::count);
    world.flow=sim::phase::playing;world.golf.players=2;
    online::pose state{};state.level=&board;state.begin(world,3);
    auto pose=state;
    pose.world.golf.aim=.73f;pose.world.golf.scores[0][1]=4;
    state=pose;
    madi::REQUIRE!(state.world.golf==pose.world.golf);

    std::array<online::intent,2> inputs{};
    inputs[1]={online::resolve_golf({.pressed=pc::right},0,true),state.generation};
    online::game::step(state,inputs,1);
    world=state.world;
    madi::EXPECT!(world.golf.player==0 && world.golf.tee==0);

    pose=state;pose.world.golf.player=1;pose.world.golf.tee=0;state=pose;
    inputs={};inputs[1]={online::resolve_golf({.pressed=pc::right},90,true),state.generation};
    online::game::step(state,inputs,2);
    world=state.world;
    madi::EXPECT!(world.golf.player==1 && world.golf.tee==1);

    // The active ball survives snapshots, and the shot follows the shooter's
    // private yaw exactly as the solo camera would. A rival swing is ignored.
    pose=state;pose.world.golf.placed=2;pose.world.position={0,0,200};
    pose.balls[0].save(pose.world);state=pose;
    auto solo=state.world;solo.yaw=90;
    madi::REQUIRE!(solo.position.z==200);
    for(unsigned t=0;t<8;++t) {
        input_packet pad{.axes={128,std::uint8_t(t<7?255:0),128,128}};
        inputs={};
        inputs[0]={online::resolve_golf({.axes={128,0,128,128}},270,true),state.generation};
        inputs[1]={online::resolve_golf(pad,90,true),state.generation};
        online::game::step(state,inputs,3+t);
        sim::TickEvents e{};
        ++solo.tick;sim::golf_step(solo,board,pad,e,3);
    }
    world=state.world;
    madi::EXPECT!(world.golf.moving && world.golf==solo.golf);
    // A released mouse charge is one stroke sample. A neutral sample later in the same tick
    // must not erase it, and the stroke does not continue into the next tick.
    {
        online::controls tick=online::resolve_golf({.axes={128,255,128,128}},90,true);
        tick.accumulate(online::resolve_golf({.axes={128,0,128,128}},90,true));
        tick.accumulate(online::resolve_golf({.axes={128,128,128,128}},90,true));
        madi::EXPECT!(tick.golf_axes[1]==0);
        madi::EXPECT!(tick.held_only().golf_axes[1]==128);
        tick.accumulate(online::resolve_golf({.axes={128,255,128,128}},90,true));
        madi::EXPECT!(tick.golf_axes[1]==0); // a pull-back after the stroke waits for the next tick
    }
    madi::EXPECT!(world.position==solo.position && world.velocity==solo.velocity && (world.velocity.x!=0 || world.velocity.y!=0));

    pose=state;pose.world.golf.player=1;pose.world.golf.players=2;pose.world.golf.moving=0;state=pose;
    state.active=1;
    inputs={};
    online::game::step(state,inputs,11);
    world=state.world;
    madi::EXPECT!(world.golf.player==0 && world.golf.players==1);
}
}
