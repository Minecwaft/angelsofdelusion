export module mojo.audit;
import std;
import hoshino;
import norma;
import sunna;
import mojo.stage;
import mojo.input;
import mojo.assets;
import mojo.audio;
import mojo.audio_assets;
import mojo.save;
import mojo.checkpoint;
import mojo.coop;

namespace mojo_checks {
using namespace mojo::sim;
using mojo::stage::StageLayout;
using style=mojo::stage::render_style;

bool crossing(World &probe,const board &map,point axis) {
    auto exit=probe.position+axis*100.f;
    unsigned moves=0;
    for (unsigned tick=0;tick<20 && probe.diode_phase;++tick) {
        TickEvents events{};
        step(probe,map,{},events);
        moves+=events.relocated;
    }
    return moves==1 && !probe.diode_phase && probe.size==1 && squared(probe.position-exit)<.00001f;
}

bool portal_pair(const StageLayout &layout) {
    if (layout.portals.empty()) return true;
    if (layout.portals.size()!=2 || layout.portals[0]==layout.portals[1]) return false;
    for (unsigned from=0;from<2;++from) {
        World actor{};
        auto center=layout.elements[layout.portals[from]].center;
        auto other=layout.elements[layout.portals[from^1]].center;
        actor.position=center+point{0,0,26};
        TickEvents e{};
        if (transport_step(actor,actor,layout,e)) return false;
        actor.position=center;
        actor.velocity={1,2,3};
        unsigned cues=0,bursts=0,arrivals=0;
        for (unsigned tick=0;tick<110;++tick) {
            e={};
            transport_step(actor,actor,layout,e);
            cues+=e.portal_sound && e.sound==3530;
            bursts+=e.portal_burst;
            arrivals+=e.relocated;
        }
        if (cues!=1 || bursts!=1 || arrivals!=1 || actor.travel!=World::transit::wait_exit ||
            actor.position!=other || actor.velocity!=point{}) return false;
        actor.position.z+=30;
        if (transport_step(actor,actor,layout,e) || actor.travel!=World::transit::ready) return false;
        actor.position=other;
        if (!transport_step(actor,actor,layout,e) || !e.portal_sound || actor.endpoint!= (from^1)) return false;
    }
    return true;
}

bool platform_cycle(const mojo::stage::platform_path &path) {
    platform_motion p{.position=path.nodes[0]};
    unsigned hops=0;
    for (unsigned tick=0;tick<10000 && hops<path.count;++tick) {
        auto before=p;
        advance_platform(p,path);
        if (!mojo::stage::finite(p.position) || p.delta!=p.position-before.position) return false;
        if (before.node==p.node) {
            if (p.fraction<=before.fraction || p.fraction>=1) return false;
        } else {
            ++hops;
            if (p.node!=hops%path.count || p.fraction || squared(p.position-path.nodes[p.node])>.00001f) return false;
        }
    }
    return hops==path.count;
}

// Isolate the cell from adjacent geometry while retaining its disc mesh,
// rotation and stage parameters.
bool cell_contact(board &fixture,const StageLayout &source,mojo::stage::element cell) {
    auto &level=fixture.stages.front();
    auto &l=level.layout;
    // LoadGridResource 242924: three stage 9-10 heights lose the radius to float rounding. Probe in local Z.
    if (cell.center.z+radius==cell.center.z) {
        if (cell.kind_enum()!=mojo::stage::element_kind::barrier) return false;
        l.elements={cell};
        if (!l.link_actors()) return false;
        auto distant=start(fixture);
        distant.position={cell.center.x,cell.center.y,source.initial.z};
        TickEvents events{};
        step(distant,fixture,{},events);
        if (events.contact || events.fell) return false;
        cell.center.z=0;
    }
    l.elements={cell};
    l.ice_addition=source.ice_addition;
    l.death_cost=source.death_cost;
    l.attraction=source.attraction;
    l.repulsion=source.repulsion;
    if (!l.link_actors()) return false;
    auto trait=mojo::stage::traits_of(cell.kind);
    auto w=start(fixture);
    w.position=cell.center+point{0,0,38};
    w.velocity.z=-7;
    w.energy.spent=10000;
    TickEvents e{};
    match (trait.render) {
        case style::block => {
            auto wrong=w;
            wrong.goal.final_blocks=false;
            wrong.color=(trait.color+1)%4;
            step(wrong,fixture,{},e);
            if (wrong.broken.test(0) || e.contact!=2 || e.impact_sound!=trait.bump) return false;
            w.color=trait.color==ice ? red : trait.color;
            w.goal.is_bonus=false;
            step(w,fixture,{},e);
            if (!w.broken.test(0) || !e.destroyed.test(0) || mojo::sim::broken_blocks(e,l,trait.color)!=1 || e.contact) return false;
            for (unsigned i=1;i<dispose_frame(trait.color);++i) dispose(w,level,e);
            unsigned refund=trait.color==ice ? l.ice_addition : 0;
            return e.cleared && !w.goal.left() && w.energy.spent==std::saturating_sub(10000u+increment,refund);
        }
        case style::barrier => {
            step(w,fixture,{},e);
            return e.contact==4 && e.impact_sound==3501 && !w.broken.test(0) && w.velocity.z>0;
        }
        case style::key or style::lock => {
            bool key=trait.render==style::key;
            auto denied=w;
            step(denied,fixture,{},e);
            if (denied.broken.test(0) || e.impact_sound!=3525) return false;
            w.color=yellow;
            denied=w;
            denied.goal.held_key=key;
            step(denied,fixture,{},e);
            if (denied.broken.test(0) || e.impact_sound!=(key?3526u:3524u)) return false;
            w.goal.held_key=!key;
            step(w,fixture,{},e);
            return w.broken.test(0) && w.goal.held_key==key && e.action_sound==(key?3517u:3518u);
        }
        case style::infuser => {
            w.color=(trait.color+1)%4;
            step(w,fixture,{},e);
            if (w.broken.test(0) || !w.color_changing || w.pending_color!=trait.color || e.infuser_sound!=trait.cue) return false;
            step(w,fixture,{},e);
            return !e.infuser_sound && !w.broken.test(0);
        }
        case style::pickup => {
            step(w,fixture,{},e);
            if (cell.kind==6) return e.shatter && w.respawn && !w.broken.test(0) && w.energy.spent==10000u+increment+1000*l.death_cost;
            if (cell.kind==13) return w.broken.test(0) && w.active!=effect::none && e.action_sound;
            return w.broken.test(0) && w.active==trait.power && e.action_sound==trait.cue;
        }
        case style::attractor or style::repulsor => {
            w.position=cell.center+point{100,0,0};
            w.velocity={};
            float force=trait.render==style::attractor ? source.attraction : source.repulsion;
            step(w,fixture,{},e);
            return (trait.render==style::attractor ? w.velocity.x<0 : w.velocity.x>0) &&
                   std::abs(w.velocity.x-force/20000.f)<.0001f && !w.velocity.y;
        }
        case style::diode or style::award => {
            bool diode=trait.render==style::diode;
            auto heading=cell.rotation+90.f*(diode ? cell.kind-42 : cell.kind-31);
            auto outward=cell.kind==35 ? point{0,0,1} : direction(90.f-heading)*(diode ? -1.f : 1.f);
            w.velocity={};
            auto denied=w;
            denied.position=cell.center-outward*40.f;
            step(denied,fixture,{},e);
            if (!e.contact || denied.diode_phase || denied.broken.test(0)) return false;
            w.position=cell.center+outward*40.f;
            step(w,fixture,{},e);
            if (diode) return w.diode_phase && e.action_sound==3513 && crossing(w,fixture,outward*-1.f);
            return w.broken.test(0) && e.action_sound==3510 &&
                   w.energy.spent==std::saturating_sub(10000u+increment,l.ice_addition);
        }
        case style::enemy or style::portal or style::none => {}
    }
    return false;
}

bool enemy_motion_check(const World &initial,const StageLayout &l,unsigned slot) {
    auto &cell=l.elements[slot];
    auto w=initial;
    auto &enemy=w.enemies[cell.enemy_index];
    if (enemy.position!=cell.center) return false;
    w.position=cell.center;
    TickEvents e{};
    enemy_contact(w,w,l,slot,e);
    if (!e.shatter || !w.respawn) return false;
    w=initial;
    w.position=cell.center;
    w.active=effect::killer;
    e={};
    enemy_contact(w,w,l,slot,e);
    if (e.shatter || e.action_sound!=3503 || !w.broken.test(slot) || w.active!=effect::none) return false;
    w=initial;
    w.velocity={};
    if (cell.kind==36) {
        if (l.guard_range<=0 || l.guard_speed<=0) return false;
        w.position=cell.center+point{l.guard_range+1,0,0};
        advance_enemy(w,l,slot);
        if (enemy.position!=cell.center || enemy.returning) return false;
        float distance=std::min(110.f,l.guard_range-1);
        w.position=cell.center+point{distance,0,0};
        advance_enemy(w,l,slot);
        float travel=l.guard_speed*.5f*std::min(1.f,distance*.01f);
        if (std::abs(enemy.position.x-cell.center.x-travel)>.001f || enemy.position.y!=cell.center.y ||
            enemy.position.z!=cell.center.z || enemy.returning!=10) return false;
        auto away=enemy.position;
        w.position=cell.center+point{0,l.guard_range+1,0};
        for (unsigned tick=0;tick<10;++tick) advance_enemy(w,l,slot);
        if (enemy.position!=away || enemy.returning) return false;
        advance_enemy(w,l,slot);
        return enemy.position.x<away.x && enemy.position.x>=cell.center.x;
    }
    point axis=cell.kind==23 ? point{1,0,0} : point{0,1,0};
    point side{axis.y,axis.x,0};
    if (enemy.velocity!=axis*l.enemy_speed || !l.enemy_speed) return false;
    // MoveEnemyActor reverses speed for each crossed leading edge in actor order.
    float speed=l.enemy_speed;
    for (unsigned tick=0;tick<600;++tick) {
        auto from=enemy.position;
        auto expected=from+axis*(speed*.5f);
        float edge=speed>0 ? 20.f : -20.f;
        for (auto &obstacle:l.elements) {
            auto k=obstacle.kind;
            // Flag 2 constructors in LoadGridResource, including the
            // separate containers for hazards, keys, locks and powers.
            if (!(k<=16 || (k>=31 && k<=35) || (k>=37 && k<=46))) continue;
            if (std::abs(dot(obstacle.center-expected,side))>45.f) continue;
            float face=dot(obstacle.center,axis)+(edge>0 ? -25.f : 25.f);
            if ((dot(from,axis)+edge-face)*edge<0 && (dot(expected,axis)+edge-face)*edge>=0)
                speed=-speed;
        }
        advance_enemy(w,l,slot);
        if (enemy.position!=expected || enemy.velocity!=axis*speed || !mojo::stage::finite(enemy.position))
            return false;
    }
    return true;
}

bool actor_inventory(const board &campaign,const board &title,const board::arenas &extra) {
    board fixture{};
    fixture.block=campaign.block;
    fixture.wall=campaign.wall;
    std::array<unsigned,mojo::stage::element_traits.size()> totals{};
    unsigned platforms=0,groups=0,distant=0,rocks=0;
    auto check=[&](unsigned group,const StageLayout &l,const World &initial) {
        ++groups;
        for (auto &rock:l.rocks) {
            if (!mojo::stage::finite(rock.center) || !mojo::stage::finite(rock.euler)) return false;
            ++rocks;
        }
        if (!portal_pair(l)) {
            std::println("Group {} transporter failure",group);
            return false;
        }
        for (auto &path:l.platforms) {
            ++platforms;
            if (!platform_cycle(path)) {
                std::println("Group {} platform {} failed",group,path.model);
                return false;
            }
        }
        unsigned enemy=0,ports=0;
        for (unsigned slot=0;slot<l.elements.size();++slot) {
            auto &cell=l.elements[slot];
            if (cell.center.z+radius==cell.center.z) {
                ++distant;
                std::println("Group {} slot {} Z {}   local contact probe",group,slot,cell.center.z);
            }
            auto render=mojo::stage::traits_of(cell.kind).render;
            bool ok=false;
            if (render==style::enemy)
                ok=cell.enemy_index==enemy++ && enemy_motion_check(initial,l,slot);
            else if (render==style::portal)
                ok=ports<l.portals.size() && l.portals[ports++]==slot;
            else ok=cell_contact(fixture,l,cell);
            if (!ok) {
                std::println("Group {} slot {} kind {} failed at {} {} {}",group,slot,cell.kind,
                             cell.center.x,cell.center.y,cell.center.z);
                return false;
            }
            ++totals[cell.kind];
        }
        if (enemy) std::println("Group {} enemies {} patrol speed {} guard speed {} radius {}",
                                group,enemy,l.enemy_speed,l.guard_speed,l.guard_range);
        return enemy==l.enemy_count && ports==l.portals.size();
    };
    for (unsigned i=0;i<campaign.stages.size();++i) {
        auto &stage=campaign.stages[i];
        if (!check(stage.group,stage.layout,start(campaign,i))) return false;
    }
    if (!check(title.stages[0].group,title.stages[0].layout,start(title))) return false;
    // The legacy multiplayer groups have no native campaign stage index.
    board arena{};
    for (unsigned i=0;i<extra.size();++i) {
        arena.stages[0].layout=extra[i];
        if (!check(mojo::assets::stage_id(i+1,mojo::campaign::regular+1),extra[i],start(arena))) return false;
    }
    auto elements=std::accumulate(totals.begin(),totals.end(),0u);
    std::println("Actor audit   {} groups   {} elements   {} platforms   {} transporter pairs   {} rock transforms",
                 groups,elements,platforms,totals[25]/2,rocks);
    for (unsigned k=1;k<totals.size();++k)
        if (mojo::stage::traits_of(k).gameplay) std::println("Kind {:2}   {}",k,totals[k]);
    // Pin coverage to the reviewed disc. A skipped layer must fail even
    // when every surviving probe succeeds.
    return groups==128 && elements==8320 && platforms==19 && distant==3 &&
           totals[23]==30 && totals[24]==31 && totals[36]==88 && totals[25]==76;
}
}

export namespace mojo_checks {
// A separate replay, plus independent restores, compare every field of each event.
// This is a neutral-input regression. The movie clock is deliberately absent.
int audit(const norma::path &image, unsigned duration) {
    auto expect=[](hoshino::observed_check c,std::source_location loc=std::source_location::current()) {
        if(!c.ok) std::println("AUDIT FAIL {}:{} -> {}",loc.file_name(),loc.line(),c.expr);
        return c.ok;
    };
    using namespace mojo::sim;
    auto src = mojo::assets::DiscAssetSource::open(image);
    if (!expect(hoshino::check!(src))) return 1;
    board demo;
    board::arenas extra{};
    auto b = board::open(*src,&demo,&extra);
    if (!expect(hoshino::check!(b))) return 1;
    if (!actor_inventory(*b,demo,extra)) return 1;
    // Use the debug selector's reset path with the complete 9-10 board.
    // All four directions occur on this clockwise quarter-turn layer.
    auto jump=start(*b);
    reset_world(jump,*b,mojo::campaign::index(9,10));
    constexpr point exits[]{{1,0,0},{0,-1,0},{-1,0,0},{0,1,0}};
    unsigned directions=0;
    auto &cells=level(*b,jump).layout.elements;
    for (unsigned slot=0;slot<cells.size();++slot) {
        auto &cell=cells[slot];
        if (cell.kind<42 || cell.kind>45) continue;
        auto axis=exits[cell.kind-42];
        auto probe=jump;
        probe.position=cell.center-axis*40.f;
        probe.position.z+=radius-25.f;
        probe.velocity=axis*2.f;
        TickEvents events{};
        step(probe,*b,{},events);
        if (probe.diode!=slot+1) continue; // Some entrances are behind colored blocks.
        if (!expect(hoshino::check!(crossing(probe,*b,axis)))) return 1;
        directions|=1u<<(cell.kind-42);
    }
    if (!expect(hoshino::check!(directions==15))) return 1;
    unsigned pages=0,holes=0;
    for(unsigned i=0;i<b->stages.size();++i) {
        bool message=!b->stages[i].help.empty();
        if(mojo::campaign::golf(i)) {holes+=message;continue;}
        pages+=message;
        auto w=start(*b,i);
        w.flow=phase::approach;
        w.blend=.999f;
        cooperative::state team{};
        team.level=&*b;team.begin(w,3);
        std::array<mojo::input_packet,players> pads{};
        team.advance(pads);
        TickEvents e{};
        step(w,*b,{},e);
        if (!expect(hoshino::check!(w.flow==(message?phase::help:phase::playing) && team.world.flow==w.flow))) return 1;
    }
    std::println("Stage help   {} campaign pages   {} Golf pages",pages,holes);
    if (!expect(hoshino::check!(pages==37 && holes==3))) return 1;
    if (!expect(hoshino::check!(demo.recording.size()==4907))) return 1;
    auto title=start(demo), title_replay=title;
    unsigned breaks=0, falls_on_title=0, title_cues=0, bumps=0;
    for (unsigned i=0;i<demo.recording.size();++i) {
        TickEvents event{}, again{};
        step(title,demo,{},event);
        step(title_replay,demo,{},again);
        if (!expect(hoshino::check!(title==title_replay && event==again && mojo::stage::finite(title.position)))) return 1;
        breaks+=event.destroyed.count();
        falls_on_title+=event.fell;
        // The live title plays these through audio_session::confirm.
        for (unsigned c=0;c<colors;++c) title_cues+=broken_blocks(event,level(demo,title).layout,c);
        title_cues+=bool(event.action_sound)+event.queued_count+bool(event.sound)+bool(event.impact_sound)+
                    bool(event.infuser_sound)+event.final_blocks+event.cleared+event.brake_sound;
        bumps+=bool(event.impact_sound);
        if (i+1==title_checkpoint) {
            constexpr point observed{-145.93358f,14.49377f,19.13434f};
            float error=std::sqrt(squared(title.position-observed));
            std::println("Title control {} center error {} red {} ice {}",title_checkpoint,error,
                         title.goal.count[red],title.goal.count[ice]);
            if (!expect(hoshino::check!(error<=.192f && title.goal.count[red]==12 && title.goal.count[ice]==32))) return 1;
        }
    }
    std::println("Title controls {} updates, {} breaks, {} falls, {} cues ({} impacts)",demo.recording.size(),breaks,
                 falls_on_title,title_cues,bumps);
    if (!expect(hoshino::check!(title_cues && title_cues>=breaks))) return 1;
    // Exercise input, contact and scoring separately from playthrough validation.
    for (unsigned hole = 0; hole < mojo::campaign::holes; ++hole) {
        auto i = mojo::campaign::count + hole;
        auto &cup = b->stages[i].extra[1].contacts;
        auto w = start(*b,i);
        TickEvents e{};
        step(w,*b,{16384,16384},e);
        for (unsigned t=0;t<100;++t) step(w,*b,{},e);
        mojo::input_packet p{};
        p.axes[1]=255;
        for (unsigned t=0;t<100;++t) step(w,*b,p,e);
        p.axes[1]=0;
        step(w,*b,p,e);
        if (!expect(hoshino::check!(w.golf.moving && e.action_sound==3551))) return 1;
        for (unsigned t=0;t<1200 && w.golf.moving;++t) step(w,*b,{},e);
        if (!w.golf.strokes[0]) {
            std::println("Shot failed to settle on hole {}",hole+1);
            return 1;
        }
        bool scored = false;
        for (auto &f : cup.faces) {
            auto probe = start(*b,i);
            probe.position = f.center + f.normal*5.f;
            probe.golf.placed = probe.golf.moving = 1;
            step(probe,*b,{},e);
            if (probe.golf.scores[hole][0] == 1 && e.sound == 3552) {
                scored = true;
                break;
            }
        }
        if (!scored) {
            std::println("No cup contact on hole {}",hole+1);
            return 1;
        }
    }
    std::println("All 18 Golf shots settled and all cups scored");
    mojo::audio::effects effects;
    if (!expect(hoshino::check!(effects.decode(*src)))) return 1;
    for (unsigned w=0;w<=mojo::campaign::golf_world;++w) {
        auto track = mojo::sound::open(*src, mojo::sound::music[w]);
        if (!track || !track->streamed() || track->channels != 2 || !track->frames()) {
            std::println("Invalid music descriptor for world {}",w);
            return 1;
        }
        if (duration < 10000) continue;
        mojo::sound::reader stream(*track);
        std::array<mojo::sound::sample,8192> pcm;
        std::uint64_t frames=0;
        while (frames < track->frames()) {
            auto n=stream.pull(pcm);
            if (!n || !*n) {
                std::println("Music decode failed in world {} at frame {}",w,frames);
                return 1;
            }
            frames += *n;
        }
        if (!expect(hoshino::check!(frames==track->frames()))) return 1;
    }
    std::println("{} effects decoded, title and {} campaign tracks plus Golf checked", effects.sounds.size(),mojo::campaign::worlds);
    // Verify each board independently. A checkpoint midway through the motion replay
    // must reproduce both gameplay and events, including dynamic actors.
    unsigned lifts = 0, enemies = 0, falls = 0;
    for (unsigned i = 0; i < mojo::campaign::count; ++i) {
        auto &def = b->stages[i];
        auto &l = def.layout;
        auto a = start(*b,i);
        a.entry_turbo = 2;
        a.energy.entry_spent = 3196;
        a.energy.spent = 7395;
        a.mods.total_ms = 85000;
        a.mods.world_ms = 60000;
        a.mods.bonus = 0x70;
        a.selected = 1;
        a.result.bonus = 6;
        auto image = mojo::save::codec<mojo::save::campaign>::encode(mojo::save::checkpoint(a));
        if (!expect(hoshino::check!(image))) return 1;
        auto slot = mojo::save::codec<mojo::save::campaign>::decode(*image);
        if (!expect(hoshino::check!(slot))) return 1;
        auto loaded = start(*b);
        loaded.tick = 123;
        loaded.active = effect::reverse;
        loaded.broken.set(0);
        mojo::save::restore(*slot,loaded,*b,{});
        if (!expect(hoshino::check!(loaded.goal.stage == i && loaded.tick == 123 && loaded.flow == phase::opening &&
            loaded.energy.spent == 3196 && loaded.used == 2 && loaded.active == effect::none &&
            !loaded.broken.count() && loaded.entry_pitch == l.pitch && loaded.entry_zoom == l.zoom))) return 1;
        if (!expect(hoshino::check!(mojo::save::checkpoint(loaded) == *slot))) return 1;
        a = start(*b,i);
        // Co-op deviation: audit the same original board with two independent
        // marbles and a shared clock, including rollback image restoration.
        cooperative::state team{};
        team.level=&*b;team.begin(a,3);
        auto replay=team;
        std::array<mojo::input_packet,players> pads{};
        using team_layout=sunna::replicated_layout<cooperative::state>;
        std::array<std::byte,team_layout::bytes> left{},right{};
        auto copy = a;
        TickEvents first{}, again{};
        lifts += unsigned(l.platforms.size());
        enemies += l.enemy_count;
        for (unsigned tick=0;tick<duration;++tick) {
            if (tick==duration/2)
                copy = std::bit_cast<World>(std::bit_cast<solo::image>(a));
            cooperative::step(team,pads,tick);
            cooperative::step(replay,pads,tick);
            team_layout::save(team,left);team_layout::save(replay,right);
            if (!expect(hoshino::check!(left==right && mojo::stage::finite(team.view(0).position) &&
               mojo::stage::finite(team.view(1).position)))) return 1;
            if(tick==duration/2) team_layout::load(replay,left);
            step(a,*b,{},first);
            step(copy,*b,{},again);
            if (!mojo::stage::finite(a.position) || a!=copy || first!=again) {
                std::println("Replay mismatch on group {} tick {}",def.group,tick);
                return 1;
            }
            if (first.fell) ++falls;
            if (tick == 239 && (!a.grounded || a.flow != phase::playing)) {
                std::println("Spawn mismatch in group {}",def.group);
                return 1;
            }
        }
        if (duration >= 10000) {
            // A second pass steers, boosts and brakes. Restore an earlier image
            // and replay the last 120 ticks without consulting the live world.
            auto drive = [&](World &world, unsigned tick, TickEvents &out) {
                mojo::input_packet packet{};
                unsigned direction = (tick/90+i)*0x9e3779b9u;
                packet.axes[0] = static_cast<unsigned char>(direction>>24);
                packet.axes[1] = static_cast<unsigned char>(direction>>16);
                packet.held = tick%500<8 ? 16384 : tick%500>=470 ? 8192 : 0;
                packet.pressed = packet.held & ~world.prior;
                packet.released = world.prior & ~packet.held;
                step(world,*b,packet,out);
            };
            a = start(*b,i);
            for (unsigned tick=0; tick<duration;) {
                auto checkpoint = std::bit_cast<solo::image>(a);
                unsigned end = std::min(duration,tick+120);
                std::array<TickEvents,120> events{};
                for (unsigned t=tick;t<end;++t)
                    drive(a,t,events[t-tick]);
                copy = std::bit_cast<World>(checkpoint);
                for (unsigned t=tick;t<end;++t) {
                    drive(copy,t,again);
                    if (events[t-tick]!=again || !mojo::stage::finite(copy.position)) {
                        std::println("Moving event mismatch on group {} tick {}",def.group,t);
                        return 1;
                    }
                }
                if (std::memcmp(&copy,&a,sizeof(a))) {
                    std::println("Moving restore mismatch on group {} tick {}",def.group,end);
                    return 1;
                }
                tick = end;
            }
        }
        if (mojo::campaign::number(i)==1)
            std::println("World {} energy {} force {} {} speed {} guard {} {} death {}",
                         mojo::campaign::world(i),l.health,l.attraction,l.repulsion,l.enemy_speed,
                         l.guard_speed,l.guard_range,l.death_cost);
        a = start(*b,i);
        a.flow = phase::complete;
        a.result.step = result_step::wipe;
        a.blend = 1;
        // Co-op deviation: a shared wipe advances both slots in one baseline.
        team.begin(a, 3);
        auto generation = team.generation;
        team.advance(pads);
        step(a,*b,{},first);
        if (!expect(hoshino::check!(team.world.flow == a.flow && team.world.goal.stage == a.goal.stage &&
            team.generation == generation + unsigned(first.next_stage) &&
            team.view(1).position == a.position))) return 1;
        if (!expect(hoshino::check!(i+1 == mojo::campaign::count ? a.flow == phase::game_complete : first.next_stage && a.goal.stage==i+1))) return 1;
    }
    std::println("{} campaign stages, {} moving platforms, {} enemies, {} neutral falls",mojo::campaign::count,lifts,enemies,falls);
    if (!expect(hoshino::check!(!falls))) return 1;
    for (unsigned i = 0; i < mojo::campaign::count; ++i) {
        auto &layout = b->stages[i].layout;
        auto actor = start(*b, i);
        TickEvents events{};
        for (unsigned tick = 0; tick < 240; ++tick)
            step(actor, *b, {}, events);
        if (!actor.grounded || actor.flow != phase::playing || !mojo::stage::finite(actor.position)) {
            std::println("Stage {} spawn failed at z={}", i+1, actor.position.z);
            return 1;
        }
        unsigned stars = 0, keys = 0;
        for (auto &elem : layout.elements) {
            bool star = is_infuser_kind(elem.kind);
            bool key = elem.kind_enum() == mojo::stage::element_kind::key;
            bool lock = elem.kind_enum() == mojo::stage::element_kind::lock;
            stars += star;
            keys += key;
            if (!star && !key && !lock)
                continue;
            // Approach a face in the populated board. Patrols or adjacent
            // terrain may obstruct individual sides, including the top.
            bool reached = false;
            constexpr point offsets[]{{0,0,32},{32,0,0},{-32,0,0},{0,32,0},{0,-32,0}};
            for (auto offset : offsets) {
                auto probe = start(*b, i);
                auto color = mojo::stage::traits_of(elem.kind_enum()).color;
                probe.color = star ? (color + 1) % 4 : yellow;
                probe.goal.held_key = lock;
                probe.position = elem.center + offset;
                step(probe, *b, {}, events);
                if (star ? events.infuser_sound == infuser_pickup_cue(color) :
                           events.action_sound == (key ? 3517u : 3518u)) {
                    reached = true;
                    break;
                }
            }
            if (!reached) {
                std::println("Group {} contact failed for kind {} at {}, {}, {} last actor {} cue {}",
                             b->stages[i].group,elem.kind,elem.center.x,elem.center.y,elem.center.z,
                             events.contact,events.action_sound);
                return 1;
            }
        }
        std::println("World {} stage {:2}   {} blocks   {} infusers   {} keys   grounded",
                     mojo::campaign::world(i), mojo::campaign::number(i), actor.goal.left(), stars, keys);
    }
    // Independent of the direct launch regression: exercise the actual intro
    // and compare an interrupted approach with an uninterrupted run.
    auto entry = start(*b);
    entry.flow = phase::title;
    TickEvents event{};
    step(entry, *b, {16384, 16384}, event);
    for (unsigned i = 0; i < 400 && entry.flow != phase::stage_hold; ++i) {
        step(entry, *b, {}, event);
        if (!expect(hoshino::check!(!entry.ms && entry.goal.left() == 27 && !event.destroyed && !event.fell))) return 1;
    }
    if (!expect(hoshino::check!(entry.flow == phase::stage_hold && entry.grounded))) return 1;
    auto accepted = entry.tick + 1;
    step(entry, *b, {16384, 16384}, event);
    if (!expect(hoshino::check!(entry.flow == phase::approach && event.sound == 3548))) return 1;
    for (unsigned i = 0; i < 34; ++i)
        step(entry, *b, {}, event);
    auto saved = std::bit_cast<solo::image>(entry);
    std::array<World, 33> approach{};
    std::array<TickEvents, 33> cues{};
    for (unsigned i = 0; i < approach.size(); ++i) {
        step(entry, *b, {}, cues[i]);
        approach[i] = entry;
    }
    if (!expect(hoshino::check!(entry.flow == phase::help && !entry.ms && entry.goal.left() == 27))) return 1;
    auto replay = std::bit_cast<World>(saved);
    for (unsigned i = 0; i < approach.size(); ++i) {
        step(replay, *b, {}, event);
        if (!expect(hoshino::check!(replay == approach[i] && event == cues[i]))) return 1;
    }
    step(entry, *b, {16384, 16384}, event);
    if (!expect(hoshino::check!(entry.flow == phase::playing && entry.ms == 17 && !event.action_sound && !entry.used))) return 1;
    std::println("Synthetic entry   stage confirm {}   help dismissed {}   timer {} ms", accepted, entry.tick,
                 entry.ms);
    struct frame {
        World state;
        TickEvents events;
        mojo::input_packet input{};
    };
    std::vector<frame> trace(10001);
    auto w = start(*b);
    trace[0].state = w;
    unsigned first = 0;
    for (unsigned i = 1; i < trace.size(); ++i) {
        auto &f = trace[i];
        step(w, *b, {}, f.events);
        f.state = w;
        if (!first && f.events.contact)
            first = i;
        if (!expect(hoshino::check!(w.flow == phase::playing && w.goal.left() == 27 && w.ms == 17 * i))) return 1;
    }
    auto &idle = trace[1307].state;
    auto delta = idle.position - point{913.0911f, .01980044f, 107.212204f};
    std::println("Idle comparison at {} ms   center error {}   first contact {}", idle.ms,
                 std::sqrt(squared(delta)), first);
    if (!expect(hoshino::check!(first && idle.grounded && (squared(delta) <= radius * radius * .0001f) &&
        (std::abs(idle.velocity.z - .18378368f) < .00001f)))) return 1;
    // Synthetic retry stress exercises both sticks after crossing the first row.
    auto stress = [&](unsigned i) {
        mojo::input_packet p{};
        if (i <= 160)
            p.axes[1] = 0;
        else if (i <= 178) {
            if (i % 2) {
                // Keep both confirmation ticks stable as pause rows change.
                if(i==161) p.held=8;
                else if(i<=161+2*mojo::pause_menu::retry) p.held=64;
                else if(i>=175) p.held=16384;
            }
        } else if (w.flow == phase::stage_hold || w.flow == phase::help) {
            p.held = 16384;
        } else if (w.flow != phase::playing) {
            // Release the card choice during approach and wait for control.
        } else if (i <= 4000 || i % 400 >= 275) {
            if (i % 500 < 8)
                p.held = 16384;
            if (i % 500 >= 240 && i % 500 < 264)
                p.held = 8192;
            unsigned key = (i / 60) * 0x9e3779b9u;
            p.axes[1] = key & 1 ? 0 : 255;
            p.axes[0] = std::uint8_t(key >> 16);
            p.axes[2] = std::uint8_t(key >> 24);
        } else if (w.goal.left()) {
            float nearest = std::numeric_limits<float>::max();
            point target{};
            unsigned slot = 0;
            for (auto &block : level(*b, w).layout.elements) {
                unsigned idx = slot++;
                bool breakable =
                    is_block_kind(block.kind) && (block.kind - 1u == w.color || w.goal.final_blocks);
                if (!breakable || w.broken.test(idx))
                    continue;
                auto delta = block.center - w.position;
                if (squared(delta) < nearest) {
                    nearest = squared(delta);
                    target = delta;
                }
            }
            auto aim = target - w.velocity * 18.f;
            auto stick = direction((aim.x || aim.y ? degrees(aim.y, aim.x) : 0.f) + w.yaw);
            auto byte = [](float x) { return std::uint8_t(std::clamp(128 + int(128 * x), 0, 255)); };
            p.axes[0] = byte(stick.x);
            p.axes[1] = byte(-stick.y);
        }
        p.pressed = p.held & ~w.prior;
        p.released = w.prior & ~p.held;
        return p;
    };
    auto host = open_host();
    if (!expect(hoshino::check!(host))) return 1;
    auto session = bind_stage(*host, *b);
    if (!expect(hoshino::check!(session))) return 1;
    auto update = [&](unsigned i) {
        return session->update_with_inputs(
            sunna::usec{i * 1000000ull / 60}, [](const auto &) noexcept {},
            [&](unsigned, sunna::tick t, sunna::usec) noexcept { return trace[t].input; });
    };
    if (!expect(hoshino::check!(!update(0)))) return 1;
    auto check = [&](World restored, bool moving = false) {
        while (restored.tick < 10000) {
            TickEvents events{};
            step(restored, *b, moving ? trace[restored.tick + 1].input : mojo::input_packet{}, events);
            auto &f = trace[restored.tick];
            if (events != f.events || restored != f.state ||
                std::memcmp(&restored, &f.state, sizeof(World)) != 0) {
                std::println("Divergence at tick {}", restored.tick);
                return false;
            }
        }
        return true;
    };
    if (!expect(hoshino::check!(check(start(*b)) && check(trace[first - 1].state) && check(idle)))) return 1;
    auto hash = hoshino::state_hash128(std::as_bytes(std::span(&w, 1)));
    std::println("Neutral 10000 ticks twice and two restores matched   {:016x}{:016x}", hash.hi, hash.lo);
    w = start(*b);
    unsigned restart = 0, clear = 0, hits = 0, boost = 0, brake = 0, ranked = 0, advance = 0, second_clear = 0;
    for (unsigned i = 1; i < trace.size(); ++i) {
        auto &f = trace[i];
        f.input = stress(i);
        step(w, *b, f.input, f.events);
        if (!expect(hoshino::check!(update(i) == 1 && session->status()))) return 1;
        auto &actual = std::as_const(*session).state();
        if (!expect(hoshino::check!(!std::memcmp(&actual.world, &w, sizeof(w)) && actual.events == f.events))) return 1;
        f.state = w;
        if (f.events.action_sound == 3527 && !boost)
            boost = i;
        if (f.events.brake_sound && !brake)
            brake = i;
        hits += f.events.destroyed.count();
        if (f.events.restarted)
            restart = i;
        if (f.events.cleared && !clear)
            clear = i;
        else if (f.events.cleared)
            second_clear = i;
        if (f.events.ranked && !ranked)
            ranked = i;
        if (!advance && f.events.next_stage)
            advance = i;
        // Broken blocks are either still breaking or no longer counted.
        auto colored =
            std::ranges::count_if(level(*b, w).layout.elements, [](auto &k) { return is_block_kind(k.kind); });
        if (f.events.fell || w.broken.count() + w.goal.left() !=
                                 colored + std::ranges::count_if(w.breaking, [](auto age) { return age != 0; }))
            return 1;
    }
    std::println("Synthetic movement   breaks {}   restart tick {}   clear tick {}", hits, restart, clear);
    std::println("First turbo {}   first brake {}", boost, brake);
    if (!expect(hoshino::check!(boost && brake && check(trace[boost].state, true) && check(trace[brake].state, true)))) return 1;
    std::println("First record {}   successor request {}   Stage 2 clear {}", ranked, advance, second_clear);
    // Stage 2 starts with the health spent in Stage 1 and its own empty ranks.
    auto &done = trace[ranked].state, &next = trace[advance].state;
    if (!expect(hoshino::check!(ranked && ranked == clear + 98 && advance == clear + 373 && done.result.records[0] == done.ms &&
        done.energy.spent == done.ms && next.goal.stage == 1 && next.energy.spent == done.ms &&
        !next.result.records[0] && check(trace[ranked - 1].state, true) && check(trace[advance - 1].state, true)))) return 1;
    if (!expect(hoshino::check!(clear && hits > 27 && restart == 219 && check(start(*b), true) &&
        check(trace[restart - 1].state, true) && check(trace[clear - 1].state, true)))) return 1;
    return 0;
}
}
