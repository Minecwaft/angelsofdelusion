module mojo.render:world_pass;
import std;
import ibuki;
import sunna;
import doro;
import rio;
import rio.windows;
import hoshino;
import aria;
import mojo.stage;
import mojo.effects;
import mojo.draw_mode;
import miyu;
import mojo.coop;
import mojo.online;
import mojo.input;
import nangong;
import mojo.live;
import mojo.lobby;
import mojo.debug;
import mojo.video;
import mojo.save;
import mojo.assets;
import norma;
import :scene;
import :draw;
import :hud_game;


namespace mojo::render {
using namespace aria;

template<bool fixed>
[[=hoshino::hot]] result<renderer::hud_setup> renderer::world_pass(const draw_args &args, const still_view *view) const noexcept {
    const auto &[cmd,target,s,b,prev,world,alpha,ui,link,controls]=args;
    bool composite=filtering || width!=layout.scene.w || height!=layout.scene.h;
    auto [pipeline,unmasked,solid_pipe,graded]=multisampled?hybrid:ordinary;
    cmd.begin_rendering(composite || multisampled?intermediate:target,{0,0,0,1},.depth=depth,
                        .resolve=multisampled?target:image_handle{})??;
    cmd.set_depth(true, true, compare::greater);
    cmd.bind(pipeline)??;
    cmd.bind_index(indices, index_type::u32)??;
    bool at_default=true,screen_model=false;
    prepass_order order;
    pipeline_handle bound = pipeline;
    auto use = [&](pipeline_handle h) -> result<void> {
        if (bound != h) {
            cmd.bind(h)??;
            bound = h;
        }
        return {};
    };
    auto depth_state = [&](bool test, bool write, compare op) {
        at_default = test && write && op == compare::greater;
        cmd.set_depth(test, write, op);
    };
    using namespace sim;
    auto center = prev.position + (world.position - prev.position) * alpha;
    auto follow = prev.follow + (world.follow - prev.follow) * alpha;
    auto focus = live::orbit_target(world,center,follow,controls && !controls->gamepad);
    float delta = stage::shortest_arc(world.yaw - prev.yaw);
    bool title = title_scene(world.flow);
    float age = std::lerp(float(prev.mods.actor_ticks),float(world.mods.actor_ticks),alpha);
    float tumble = age * (4.f*sim::ratio);
    auto spin=effects::axis_angle({0,0,1},tumble);
    auto pickup_rotation=effects::axis_angle({1,1,1},tumble);
    auto lock_rotation=effects::mul_quat(spin,effects::axis_angle({1,0,0},90.f));
    float yaw = title ? s.title().yaw : prev.yaw + delta * alpha;
    float pitch = title ? s.title().pitch : std::lerp(prev.pitch, world.pitch, alpha);
    auto camera = fixed ? view->camera : effects::view_basis::from(yaw, title ? 30.f : 0.f, pitch);
    auto &level = sim::level(b, world);
    // gStageTargetTime and the stage number from the active campaign stage.
    unsigned world_number = campaign::world(world.goal.stage);
    unsigned stage_number = fixed ? view->stage_number : campaign::number(world.goal.stage);
    unsigned target_ms = fixed ? view->target_ms : 1000 * level.layout.target;
    cmd.push(effects::scene_parameters{title ? s.title().lights : level.layout.lights, camera},
             sizeof(constants));
    auto viewport=layout.hud;
    float gutter=layout.gutter;
    auto clip=[&](unsigned w,unsigned h) {
        auto bounds=title?viewport:layout.content;
        auto x=std::min((w-1)/2,unsigned(std::round((1-bounds[0])*w*.5f)));
        auto y=std::min((h-1)/2,unsigned(std::round((1-bounds[1])*h*.5f)));
        return cmd.set_scissor(x,y,w-x*2,h-y*2);
    };
    clip(layout.scene.w,layout.scene.h)??;
    constants pc{base,
                 0,
                 sampler_slot,
                 {},
                 {focus.x, focus.y, focus.z, std::lerp(prev.zoom, world.zoom, alpha)},
                 layout.world};
    // Preserve the authored title and original-pose comparison camera.
    if(title || fixed) pc.projection={camera.horizontal*viewport[0],camera.vertical*viewport[1]};
    if (title)
        pc.eye = {130, 160, 26.1091f, s.title().zoom};
    if constexpr (fixed) pc.eye = view->eye;
    for (unsigned i = 0; i < 4; ++i)
        pc.roll[i] = std::lerp(prev.roll[i], world.roll[i], alpha);
    const float eye_dist = std::hypot(pc.eye[0] - camera.depth.x * pc.eye[3],
                                      pc.eye[1] - camera.depth.y * pc.eye[3],
                                      pc.eye[2] - camera.depth.z * pc.eye[3]);
    // Delay only sky geometry. The first non-promotable part closes the
    // opaque prefix, after which submission remains in authored order.
    struct draw_part { constants state; pipeline_handle pipe; part mesh; };
    std::inplace_vector<draw_part,32> background_parts;
    struct [[=hoshino::packed{32, 4}]] pose { decltype(pc.model) model,roll; };
    static_assert(sizeof(pose)==32);
    std::inplace_vector<pose,128> poses;
    draw_part run{};
    auto submit_run=[&]() -> result<void> {
        if(poses.empty()) return {};
        use(run.pipe)??;
        auto &p=run.state;
        auto face=run.mesh.face();
        auto mode=face && textures[run.mesh.texture].opaque?
            (p.hud==draw_mode::reflection?cull_mode::front:cull_mode::back):cull_mode::none;
        cmd.set_cull(mode,face.value_or(front_face::counter_clockwise))??;
        if(poses.size()>1) {
            auto slice=cmd.upload(std::as_bytes(std::span(poses)))??;
            p.reserved|=0x80000000u;
            cmd.push(slice.address,sizeof(constants)+sizeof(effects::scene_parameters));
        }
        cmd.push(p);
        cmd.draw_indexed(run.mesh.count,unsigned(poses.size()),run.mesh.first);
        poses.clear();
        return {};
    };
    auto flush_sky=[&]() -> result<void> {
        submit_run()??;
        cmd.set_cull(cull_mode::none,front_face::counter_clockwise)??;
        for(auto &item:background_parts) {
            use(item.pipe)??;
            cmd.push(item.state);
            cmd.draw_indexed(item.mesh.count,1,item.mesh.first);
        }
        background_parts.clear();
        return {};
    };
    auto emit = [&](object id, stage::point pos, float scale) -> result<void> {
        constexpr unsigned sky_ids[]{nebula,sky,stars};
        namespace at = slots;
        pc.reserved = id >= at::terrain ? unsigned(ground)
                    : id >= at::actors ? unsigned(id - at::actors + at::first_actor < at::first_solid_actor ? ball : solid)
                    : id >= at::skies ? sky_ids[(id - at::skies) % 3]
                    : id >= at::stages ? unsigned(id - at::stages) % 2 : unsigned(id);
        pc.model = {pos.x, pos.y, pos.z, scale};
        bool background = (id >= slots::skies && id < slots::actors) || id == title_sky;
        // Draw opaque parts first only if both part and eye are inside every sky layer.
        // World 2's island and world 5's clouds can cross that boundary.
        float extent = background || order.barrier ? 0.f : std::hypot(pos.x, pos.y, pos.z) + s.outer[id] * std::abs(scale);
        bool inside = std::max(extent, eye_dist) < order.clear_radius;
        for (auto part : s.parts[id]) {
            auto texture = part.texture;
            if (id == actor(3069) || id == actor(3071)) {
                auto &strip = s.animations[id == actor(3071)];
                texture = strip[(world.mods.actor_ticks / 4) % strip.size()];
            }
            auto &tex = textures[texture];
            pc.image = tex.slot;
            if (pc.reserved!=transport)
                pc.modulation[3] = tex.cutout ? -1.f : 1.f;
            // A fully opaque part in the default depth state draws in the first pass, without
            // blending (alpha 1 made blending a copy) and with early depth tests.
            bool covers = at_default && pc.hud==draw_mode::scene && tex.opaque && pc.modulation[3] == 1.f;
            bool early = order.promote(covers, background, inside, s.inner[id]);
            auto pipe=screen_model?overlay:covers?solid_pipe:
                (pc.hud==draw_mode::scene || pc.hud==draw_mode::reflection) && tex.clear?(tex.cutout?pipeline:graded):unmasked;
            if(background && !order.barrier && background_parts.size()<background_parts.capacity()) {
                background_parts.unchecked_push_back({pc,pipe,part});
                continue;
            }
            if(!early && !background_parts.empty()) {
                order.barrier=true;
                flush_sky()??;
            }
            if(screen_model || !at_default) {
                use(pipe)??;
                cmd.push(pc);
                cmd.draw_indexed(part.count,1,part.first);
                continue;
            }
            // Merge only consecutive equal material and mesh runs. Reflections,
            // cutouts and alpha blends retain their original ordering.
            auto &p=run.state;
            if(!poses.empty() && (run.mesh.first!=part.first || run.mesh.count!=part.count ||
               run.pipe!=pipe || p.image!=pc.image || p.hud!=pc.hud || p.reserved!=pc.reserved ||
               p.modulation!=pc.modulation || poses.size()==poses.capacity())) submit_run()??;
            if(poses.empty()) run={pc,pipe,part};
            poses.unchecked_push_back({pc.model,pc.roll});
        }
        return {};
    };
    // DrawSpark 24c7f0. One ring allocation and one instanced draw for
    // the center trail, the seven local trails, their heads and the halo.
    auto marble_particles = [&](stage::point pos) -> result<void> {
        order.barrier = true;
        use(unmasked)??;
        auto &current = title && !fixed ? demo : world;
        auto &prior = title && !fixed ? previous_demo : prev;
        auto &fx = sparks;
        float t = fixed || (!title && !(link && link->in_game && link->confirmed.flow==phase::playing) && world.flow != phase::complete && world.flow != phase::game_over &&
                          !flyby(world.flow) && world.flow != phase::playing && world.flow != phase::help)
                      ? 1.f
                      : alpha;
        auto &blocks = bursts;
        bool hide = current.hidden() || (world.flow == phase::complete && world.result.age > 20);
        auto orbit_capacity=[](const stage::marble_effect &o) {
            return o.center_count+2+o.count*(o.samples+1);
        };
        unsigned extra=0;
        unsigned impacts = fixed ? 0 : contact.impact_size(), skids = fixed ? 0 : contact.brake_size(),
                 boosts = fixed ? 0 : contact.turbo_size();
        auto &elements = title ? s.title().elements : level.layout.elements;
        unsigned infusers = 0;
        for (auto &elem : elements)
            infusers += is_infuser_kind(elem.kind);
        if(link) for(unsigned i=0;i<sim::players;++i) if(link->visible&(1u<<i)) {
            auto &p=partners_fx[i];
            extra+=orbit_capacity(orbits[i]);impacts+=p.impact_size();skids+=p.brake_size();boosts+=p.turbo_size();
        }
        if (hide && !extra && !blocks.size() && !impacts && !skids && !boosts && !infusers && !level.layout.enemy_count)
            return {};
        unsigned capacity = orbit_capacity(fx) + extra + blocks.size() + impacts + skids +
                            boosts + effects::star_orbit::capacity * infusers + level.layout.enemy_count;
        auto slice = cmd.allocate(capacity * sizeof(stage::vertex), 64)??;
        unsigned n = 0;
        auto put = [&](stage::point p, float radius, float opacity) {
            stage::vertex v{p, {2.f * radius, opacity, 0}, 0, 0};
            std::memcpy(slice.bytes.data() + sizeof(v) * n++, &v, sizeof(v));
        };
        auto orbit=[&](const stage::marble_effect &fx, const World &prior,const World &current,point pos) {
            float spark_opacity = (current.color_changing || prior.color_changing)
                                      ? std::lerp(prior.spark_alpha, current.spark_alpha, t) / 128.f
                                      : 1.f;
            for (unsigned j = 0; j < fx.center_count; ++j) {
                auto c = fx.centers[j];
                if (!fixed && (j + 1 < fx.center_count || fx.center_count == fx.length))
                    c = ibuki::lerp(fx.centers[j + 1], c, t);
                put(c, 40.f - .4f * j,
                    std::max(0.f, std::lerp(prior.center_alpha, current.center_alpha, t) - .01f*j) / 128.f);
            }
            if (fx.center_count)
                put(pos, 4.f, current.center_alpha / 128.f);
            for (auto &trail : fx.trails) {
                auto at = [&](unsigned j) {
                    auto d = ibuki::lerp(trail[j + 3], trail[j], t);
                    return pos + d;
                };
                for (unsigned j = 0; j < fx.samples; ++j)
                    put(at(j), 2.f, float(unsigned(128.f - 2.304f * j)) / 128.f * spark_opacity);
                if (fx.samples)
                    put(at(0), 4.f, spark_opacity);
            }
            // 24f3c4 passes the 500-unit expansion to UpdateBallParticles.
            // Only the orbit expands. The center billboard stays at its pulse size.
            put(pos, std::lerp(fx.halo(fx.previous_pulse), fx.halo(fx.pulse), t), 1.f);
        };
        if(!hide) orbit(fx,prior,current,pos);
        // DrawImpactParticles 24ca40 binds 3001 plus the marble color.
        if constexpr (!fixed)
            contact.draw_impact(t, put);
        auto batch = pc;
        batch.hud = draw_mode::spark;
        unsigned first = 0;
        auto flush = [&](unsigned texture) {
            if (n > first) {
                batch.image = textures[texture].slot;
                batch.address = slice.address + first * sizeof(stage::vertex);
                cmd.push(batch);
                cmd.draw(6, n - first);
            }
            first = n;
        };
        flush(s.sparks[current.color]);
        if(link) for(unsigned i=0;i<sim::players;++i) if(link->visible&(1u<<i)) {
            auto &v=link->other[i];
            auto &p=partners_fx[i];
            auto &old=link->previous[i];
            if(!v.hidden() && !(world.flow==phase::complete && world.result.age>20))
                orbit(orbits[i],old,v,old.position+(v.position-old.position)*t);
            p.draw_impact(t,put);flush(s.sparks[v.color]);
            p.draw_brake(t,put);flush(s.skid);
            p.draw_turbo(t,put);flush(s.trail);
        }
        if (!title && !fixed) {
            for (unsigned slot=0;slot<elements.size();++slot) {
                auto &elem = elements[slot];
                if (!stage::enemy_kind(elem.kind) || world.broken.test(slot)) continue;
                auto &enemy = world.enemies[elem.enemy_index];
                auto a = prev.enemies[elem.enemy_index].position;
                float phase = (float(enemy.age%40)+t)*.31415927f*sim::ratio;
                put(a+(enemy.position-a)*t,20.f+10.f*std::cos(phase),1.f);
            }
            flush(s.halo);
        }
        // DrawStarParticles 24bea0 binds 3009..3012 for orbiting sparks and center halo.
        if (infusers) {
            for (unsigned c = 0; c < 4; ++c) {
                unsigned index = 0;
                for (auto &elem : elements)
                    if (is_infuser_kind(elem.kind)) {
                        if (elem.kind == 17u + c)
                            star_fx[index].draw(elem.center, t, put);
                        ++index;
                    }
                flush(s.infuser_sparks[c]);
            }
        }
        // DrawExplosionParticles binds 3001 plus each burst's color.
        for (unsigned c = 0; c < sim::colors; ++c) {
            blocks.draw(t, put, c);
            flush(s.sparks[c]);
        }
        if constexpr (!fixed) {
            contact.draw_brake(t, put);
            flush(s.skid);
            contact.draw_turbo(t, put);
            flush(s.trail);
        }
        return {};
    };
    auto particle = [&](unsigned color, stage::point pos, float diameter) -> result<void> {
        order.barrier = true;
        use(unmasked)??;
        pc.hud = draw_mode::billboard;
        pc.model = {pos.x, pos.y, pos.z, diameter};
        pc.image = textures[s.sparks[color]].slot;
        cmd.push(pc);
        cmd.draw(6);
        pc.hud = draw_mode::scene;
        return {};
    };
    // Opaque parts draw before the sky, so depth tests reject the sky fragments they cover.
    // Ties between opaque parts resolve as before because their relative order holds.
    auto draw_geometry = [&]() -> result<void> {
    auto marble_rotation = pc.roll;
    pc.roll = fixed ? view->background : backdrop.background(alpha);
    if (title) {
        emit(title_sky, {}, 1)??;
        pc.roll = marble_rotation;
        emit(title_wall, {}, 1)??;
        constexpr object labels[]{red, green, blue, yellow, ice};
        pc.roll = {0, 0, 0, 1};
        for (unsigned pass = 0; pass < 2; ++pass) {
            pc.hud = pass ? draw_mode::scene : draw_mode::reflection;
            if (pass)
                emit(title_floor, {}, 1)??;
            for (unsigned i = 0; i < s.title().elements.size(); ++i) {
                auto block = s.title().elements[i];
                if (is_infuser_kind(block.kind))
                    emit(star_base, block.center, 1)??;
                if (!is_block_kind(block.kind) || (fixed ? world.broken.test(i) : demo.broken.test(i)))
                    continue;
                emit(labels[stage::traits_of(block.kind).color], block.center, -1)??;
            }
        }
        pc.roll = marble_rotation;
        if constexpr (!fixed)
            for (unsigned i=0;i<4;++i)
                pc.roll[i]=std::lerp(previous_demo.roll[i],demo.roll[i],alpha);
        auto marble = fixed ? center : previous_demo.position+(demo.position-previous_demo.position)*alpha;
        if (fixed || !demo.hidden())
            emit(marble_model(fixed ? world.color : demo.color),marble,.7f)??;
        flush_sky()??;
        depth_state(true, false, compare::greater_or_equal);
        marble_particles(marble)??;

    } else {
        emit(layer(world_number,0), {}, 1)??;
        pc.roll = fixed ? view->belt : backdrop.asteroids(alpha);
        // DrawEnvironmentModelLayer rotates the light basis independently of Q2.
        float light_angle =
            (fixed ? view->belt_light : float(backdrop.belt_light) - stage_rate.y * (1 - alpha)) + 2.f;
        auto light = direction(light_angle);
        auto saved_modulation = pc.modulation;
        pc.modulation[0] = light.x;
        pc.modulation[1] = light.y;
        emit(layer(world_number,1), {}, 1)??;
        pc.modulation = saved_modulation;
        pc.roll =
            fixed ? view->starfield : backdrop.starfield(alpha);
        emit(layer(world_number,2), {}, 1)??;
        if constexpr (fixed) {
            for (auto &a : view->rocks) {
                pc.roll = a.rotation;
                emit(rock, a.center, 1)??;
            }
        } else {
            pc.roll = backdrop.moon_rock(alpha);
            for (auto &r : level.layout.rocks) {
                emit(rock, r.center, 1)??;
            }
        }
        pc.roll = marble_rotation;
        emit(stage_wall(world.goal.stage), {}, 1)??;
        // DrawReflections 24a250 mirrors eligible actors through the ground plane.
        auto draw_elements = [&]() -> result<void> {
            constexpr object models[]{red, green, blue, yellow, ice};
            unsigned i = 0;
            for (auto &elem : level.layout.elements) {
                auto slot = i++;
                auto elem_rot = s.element_rotations[world.goal.stage][slot];
                using style=stage::render_style;
                auto &spec=stage::traits_of(elem.kind);
                match(spec.render) {
                case style::none => {}
                case style::portal => {
                    pc.roll = spin;
                    emit(portal_model, elem.center, 1.5f)??;
                }
                case style::award => {
                    if (!world.broken.test(slot)) {
                        pc.roll = elem_rot;
                        emit(world.has(0x40) && spec.model_group ? actor(spec.model_group) : solid, elem.center, -1)??;
                    }
                }
                case style::diode => {
                    pc.roll = elem_rot;
                    emit(actor(spec.model_group), elem.center, -1)??;
                }
                case style::attractor or style::repulsor => {
                    pc.roll = elem_rot;
                    emit(actor(spec.model_group), elem.center, 1)??;
                    pc.roll = effects::axis_angle({0,0,1}, age*(spec.render==style::attractor ? -10.f : 10.f));
                    emit(actor(spec.container_group), elem.center, 1)??;
                }
                case style::enemy => {
                    if (!world.broken.test(slot)) {
                        for (unsigned j=0;j<4;++j)
                            pc.roll[j] = std::lerp(prev.enemies[elem.enemy_index].roll[j],
                                                   world.enemies[elem.enemy_index].roll[j], alpha);
                        auto a = prev.enemies[elem.enemy_index].position;
                        auto b = world.enemies[elem.enemy_index].position;
                        emit(actor(spec.model_group), a+(b-a)*alpha, 1)??;
                    }
                }
                case style::pickup => {
                    if (!world.broken.test(slot)) {
                        pc.roll = pickup_rotation;
                        emit(actor(spec.model_group), elem.center, 1)??;
                        pc.roll = elem_rot;
                        emit(spec.container_group ? actor(spec.container_group) : container_yellow, elem.center, -1)??;
                    }
                }
                case style::barrier => {
                    pc.roll = elem_rot;
                    emit(solid, elem.center, -1)??;
                }
                case style::infuser => {
                    pc.roll = elem_rot;
                    emit(star_base, elem.center, 1)??;
                }
                case style::key or style::lock or style::block => {
                    bool block=spec.render==style::block;
                    auto model=block?models[spec.color]:container_yellow;
                    unsigned frame = world.breaking[slot];
                    if (frame) {
                        float progress = float(frame - 1);
                        if (frame > 1 && prev.breaking[slot] + 1 == frame)
                            progress -= 1 - alpha;
                        if (model == ice) {
                            // DrawIceBlockActorModel flattens only the Z scale.
                            pc.roll = elem_rot;
                            pc.modulation[2] = std::pow(.65f, progress);
                            emit(ice, elem.center, -1)??;
                            pc.modulation[2] = 0;
                            continue;
                        }
                        float half = progress * 10.f * std::numbers::pi_v<float> / 180.f;
                        pc.roll = effects::mul_quat(elem_rot, {0, 0, std::sin(half), std::cos(half)});
                        emit(model, elem.center, -std::pow(.85f, progress))??;
                        continue;
                    }
                    if (world.broken.test(slot))
                        continue;
                    if(!block) {
                        bool key=spec.render==style::key;
                        pc.roll=key?pickup_rotation:lock_rotation;
                        emit(key?key_model:lock_model,elem.center,1)??;
                    }
                    float pulse = world.pulse.state[slot] || prev.pulse.state[slot]
                                      ? std::lerp(prev.pulse.scale[slot], world.pulse.scale[slot], alpha)
                                      : 1.f;
                    pc.roll = elem_rot;
                    emit(model, elem.center, -pulse)??;
                }
                }
            }
            pc.roll = marble_rotation;
            return {};
        };
        float scale = std::lerp(prev.result.scale, world.result.scale, alpha);
        scale *= std::lerp(prev.size, world.size, alpha);
        // Co-op deviation: both passes and every slot share the original
        // power-up and unlocked skin precedence.
        auto ball_model=[](const World &v) {
            if(campaign::golf(v.goal.stage)) return actor(3091+v.golf.player);
            if(v.active==effect::steel) return actor(3021);
            if(v.selected) return actor(3022+(v.selected-1)*4+v.color);
            return marble_model(v.active==effect::spectrum?(v.mods.actor_ticks/6)%4:v.color);
        };
        auto active_ball=ball_model(world);
        // Co-op deviation: draw other marbles in both passes using their
        // own material, rotation and size, without changing the local camera.
        auto partners=[&]() -> result<void> {
            if(!link) return {};
            for(unsigned i=0;i<sim::players;++i) if(link->visible&(1u<<i)) {
                auto &v=link->other[i];
                if(v.hidden()) continue;
                auto &old=link->previous[i];
                auto model=ball_model(v);
                for(unsigned j=0;j<4;++j) pc.roll[j]=std::lerp(old.roll[j],v.roll[j],alpha);
                auto pos=old.position+(v.position-old.position)*alpha;
                float size=std::lerp(old.size,v.size,alpha)*std::lerp(old.result.scale,v.result.scale,alpha);
                if(size>0 && (pc.hud!=draw_mode::reflection || pos.z>=0)) emit(model,pos,size)??;
            }
            pc.roll=marble_rotation;
            return {};
        };
        if (level.layout.reflections_enabled) {
            // Ground material 100:10 keeps the underlying environment visible.
            pc.hud = draw_mode::reflection;
            partners()??;
            if (!world.hidden() && center.z >= 0 && scale > 0)
                emit(active_ball, center, scale)??;
            draw_elements()??;
        }
        pc.hud = draw_mode::scene;
        emit(stage_ground(world.goal.stage), {}, 1)??;
        emit(terrain(world.goal.stage,0),{},1)??;
        for (unsigned i=0;i<level.layout.platforms.size();++i) {
            auto a = prev.lifts[i].position, b = world.lifts[i].position;
            emit(terrain(world.goal.stage,level.layout.platforms[i].model), a+(b-a)*alpha,1)??;
        }
        if (campaign::golf(world.goal.stage)) {
            emit(terrain(world.goal.stage,1),{},1)??;
            auto &g = world.golf;
            for (unsigned i=0; i<g.players; ++i)
                if (i!=g.player && (g.placed & (1u<<i)) && !g.scores[stage_number-1][i] &&
                    !(g.dropped & (1u<<i))) {
                    auto pos = prev.golf.positions[i];
                    pc.roll = golf_rolls[i];
                    emit(actor(3091+i),pos+(g.positions[i]-pos)*alpha,.7f)??;
                }
            pc.roll = marble_rotation;
            if (g.holed) scale=0;
        }
        partners()??;
        if (!world.hidden() && scale > 0)
            emit(active_ball, center, scale)??;
        draw_elements()??;
        flush_sky()??;
        depth_state(true, false, compare::greater_or_equal);
        float beam = std::lerp(prev.result.beam, world.result.beam, alpha);
        if (beam > 0 && world.flow == phase::complete) {
            float age = std::lerp(float(prev.result.age), float(world.result.age), alpha);
            pc.roll = effects::axis_angle({0, 0, 1}, 5 * age);
            pc.modulation[3] = std::clamp(1.f - .009f * std::max(0.f, age - 20.f), 0.f, 1.f);
            // Co-op deviation: clear beams originate at each marble's own height.
            if(!link || !link->in_game || !world.hidden()) emit(transport, {center.x, center.y, world.origin_z}, beam)??;
            if(link) for(unsigned i=0;i<sim::players;++i) if(link->visible&(1u<<i)) {
                auto &v=link->other[i];
                if(!v.hidden()) emit(transport,{v.position.x,v.position.y,v.origin_z},beam)??;
            }
        }
        // DrawTransporterParticles 26fd70 selects 3001 + subtype 4.
        for (unsigned i = 0; i < level.layout.portals.size(); ++i) {
            auto p = level.layout.elements[level.layout.portals[i]].center;
            p.z -= 5;
            float size = world.traveling() && i == world.endpoint ? 5.f * world.portal_phase[i]
                : 20.f + 5.f * std::cos(world.portal_phase[i]);
            // Co-op deviation: either traveler can light the shared endpoint.
            bool occupied=world.traveling() && i==world.endpoint;
            if(link) for(unsigned j=0;j<sim::players;++j) if(link->visible&(1u<<j)) {
                auto &v=link->other[j];
                if(v.traveling() && i==v.endpoint) {
                    float radius=5.f*v.portal_phase[i];
                    size=occupied?std::max(size,radius):radius;
                    occupied=true;
                }
            }
            particle(4, p, size * 2)??;
        }
        if (!campaign::golf(world.goal.stage)) marble_particles(center)??;

    }
    return {};
    };
    draw_geometry()??;
    cmd.end_rendering();
    if(composite) {
        cmd.sample(intermediate)??;
        cmd.begin_rendering(target,{0,0,0,1})??;
        cmd.bind(resolve)??;
        clip(width,height)??;
        miyu::overlay_constants pass{};
        pass.image=color_slot;pass.sampler=ui_slot;
        pass.hud=filtering?miyu::overlay_mode::resolve_filtered:miyu::overlay_mode::resolve;
        pass.eye={1.f/layout.scene.w,1.f/layout.scene.h,float(layout.scene.w),float(layout.scene.h)};
        cmd.push(pass);cmd.draw(3);
    } else cmd.begin_rendering(target,std::nullopt)??;
    cmd.bind(overlay)??;
    bound=overlay;
    clip(width,height)??;
    if(!title) {
        // DrawActorScreenModel 247a90 renders HUD flying key in screen coords (-256, -108) -> corner/center.
        if (world.goal.key_hud_mode == 1 || world.goal.key_hud_mode == 3) {
            float kt = std::lerp(prev.goal.key_hud_t, world.goal.key_hud_t, alpha);
            float f = world.goal.key_hud_mode == 1 ? kt : 1.f - kt;
            float kscale = world.goal.key_hud_mode == 1 ? 3.f - 1.5f * kt : 1.f + kt;
            float dyaw = stage::shortest_arc(world.goal.key_yaw - prev.goal.key_yaw);
            float kyaw = prev.goal.key_yaw + dyaw * alpha;
            auto hud_cam = effects::view_basis::from(0.f, 0.f, 0.f);
            stage::lighting hud_lights = level.layout.lights;
            cmd.push(effects::scene_parameters{hud_lights, hud_cam}, sizeof(constants));
            screen_model=true;
            cmd.bind_index(indices,index_type::u32)??;
            pc.hud = draw_mode::scene;
            pc.eye = {0, 0, 0, 520.f};
            pc.projection = {hud_cam.horizontal * viewport[0], hud_cam.vertical * viewport[1]};
            pc.roll = effects::mul_quat(effects::axis_angle({0, 0, 1}, kyaw),
                                        effects::axis_angle({1, 0, 0}, 180.f));
            pc.modulation = {0, 0, 0, 1};
            emit(key_model, {(-256.f - gutter * 520.f / (320.f * hud_cam.horizontal)) * f, -108.f * f, 0.f}, kscale)??;
        }
    }
    return hud_setup{pc,camera,focus,title,world_number,stage_number,target_ms};
}

[[=hoshino::hot]] result<void> renderer::draw(recorder &cmd, image_handle target, const scene &s, const sim::board &b,
                  const sim::World &prev, const sim::World &world, float alpha, const live::menu &ui,
                  const live::connection *link,
                  live::input *controls) const noexcept {
    draw_args args{cmd,target,s,b,prev,world,alpha,ui,link,controls};
    auto setup = world_pass<false>(args, nullptr)??;
    return hud_pass(args,setup);
}
[[=hoshino::hot]] result<void> renderer::draw_still(recorder &cmd, image_handle target, const scene &s,
                  const sim::board &b, const sim::World &world, const live::menu &ui,
                  const still_view &view) const noexcept {
    draw_args args{cmd,target,s,b,world,world,1.f,ui,nullptr,nullptr};
    auto setup = world_pass<true>(args, &view)??;
    return hud_pass(args,setup);
}
}
