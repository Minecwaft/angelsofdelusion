export module mojo.render:draw;
import std;
import ibuki;
import sunna;
import doro;
import rio;
import rio.windows;
import hoshino;
import aria;
import mojo.stage;
import mojo.pack;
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


namespace mojo::render {
using namespace aria;

// Co-op deviation: keep one confirmed particle checkpoint and rebuild the
// bounded speculative suffix after every correction. No GPU objects are copied.
export struct campaign_effects {
    effects::environment backdrop{};
    unsigned transition_type{};
    bool revealing{};
    stage::point stage_rate{}, title_rate{};
    stage::marble_effect sparks{};
    effects::explosions bursts{};
    effects::sparks contact{};
    // Co-op deviation: remote brake, impact and boost particles have separate
    // lifetimes so they cannot evict the local marble's trail.
    std::array<effects::sparks,sim::players> partners_fx{};
    std::array<stage::marble_effect,sim::players> orbits{};
    // Golf keeps one roll in the world, the active golfer's. Each waiting ball shows the roll it
    // had when its golfer's turn ended instead of turning with the ball in play.
    static constexpr unsigned golfers=std::tuple_size_v<decltype(sim::golf_round{}.positions)>;
    std::array<std::array<float,4>,golfers> golf_rolls=[] {
        std::array<std::array<float,4>,golfers> r{};
        for(auto &q:r) q={0,0,0,1};
        return r;
    }();
    unsigned focus_slot{};
    unsigned power{}, tile{}, elapsed_ms{};
    bool switching{};
};
export struct effect_state : campaign_effects {
    // The title replay never participates in campaign corrections.
    sim::World demo{}, previous_demo{};
    sim::TickEvents demo_events{};
    std::vector<effects::star_orbit> star_fx;
    const scene *source{};
    [[=hoshino::hot]] void copy_campaign(const effect_state &from) noexcept
        pre(star_fx.size()==from.star_fx.size() && source==from.source) {
        static_cast<campaign_effects&>(*this)=from;
        std::ranges::copy(from.star_fx,star_fx.begin());
    }
    // DrawSPPower switches strips at frame zero and rests at the middle tile.
    void animate_power(const sim::World &w) noexcept {
        if (!source || w.flow != sim::phase::playing) return;
        unsigned next = unsigned(w.active);
        if (source->status_icons[next].tiles.empty()) next = 0;
        auto &strip = source->status_icons[power].tiles;
        if (!switching && next == power) return;
        switching = true;
        elapsed_ms += sim::increment;
        if (elapsed_ms < strip[tile].ms) return;
        elapsed_ms = 0;
        tile = (tile+1)%strip.size();
        if (!tile) power = next;
        if (power == next && tile == source->status_icons[power].tiles.size()/2)
            switching = false;
    }
    void clear_effects() noexcept {
        switching = false;
        elapsed_ms = power = 0;
        tile = source ? unsigned(source->status_icons[0].tiles.size()/2) : 0;
        sparks = {};
        bursts.slots = {};
        contact = {};partners_fx={};orbits={};
        golf_rolls=campaign_effects{}.golf_rolls;
        std::ranges::fill(star_fx, effects::star_orbit{});
    }
    void advance(const sim::World &world, bool reset = false) noexcept {
        bool title = sim::title_scene(world.flow);
        demo_events = {};
        // DrawOyOverlays selects the next wipe only after the current one.
        if (revealing && world.flow == sim::phase::stage_in)
            transition_type = bursts.random.next() % 5;
        revealing = world.flow == sim::phase::retry_open;
        backdrop.tick(title ? title_rate : stage_rate, title, reset);
        if (reset)
            clear_effects();
        if (world.flow == sim::phase::playing || world.flow == sim::phase::game_over ||
            world.flow == sim::phase::complete || sim::title_scene(world.flow))
            bursts.tick();
        if (world.flow == sim::phase::playing || sim::flyby(world.flow) ||
            (world.flow == sim::phase::complete && world.result.age <= 20) || world.flow == sim::phase::help) {
            sparks.tick(world.position, world.orbit_radius);
        } else if (sim::title_scene(world.flow)) {
            auto &board = source->demo;
            if (reset || demo.tick>=board.recording.size() || demo.flow!=sim::phase::playing) {
                demo=sim::start(board);
                if (!reset) clear_effects();
            } else
                for (unsigned i = 0; i < source->title_stars; ++i)
                    star_fx[i].tick(bursts.random);
            previous_demo=demo;
            auto &events=demo_events;
            sim::step(demo,board,{},events);
            // DrawSPHUD plays 3567 and draws the clock, and the title draws no stage HUD.
            events.target_sound=false;
            if (events.relocated) previous_demo=demo;
            events.destroyed.for_each([&](unsigned i) noexcept {
                auto &block=source->title().elements[i];
                if (sim::is_block_kind(block.kind))
                    bursts.spawn(block.center,false,static_cast<unsigned char>(block.kind-1));
            });
            sparks.tick(demo.position,demo.orbit_radius);
        }
    }
    void advance_marble(const sim::World &world, const sim::TickEvents &events,
                        const stage::StageLayout &layout,stage::marble_effect &orbit,
                        effects::sparks &particles,unsigned slot,bool team=true) noexcept {
        if (world.flow == sim::phase::complete && world.result.age >= 20 && (!team || !world.hidden()) &&
            world.result.step != sim::result_step::wipe) {
            auto &r = world.result;
            bursts.transport({world.position.x, world.position.y, world.origin_z}, 50, true,0,300,slot);
            if (r.age > 20 && r.age <= 45)
                bursts.transport(world.position, 25.f * (r.scale / .97f), false, world.color);
        }
        // DrawImpactParticles 24CC0C ages the last draw's sparks even while
        // the ball moves behind an entry card. Keep brake and turbo on gameplay time.
        bool running = world.flow == sim::phase::playing || world.flow == sim::phase::game_over ||
                       world.flow == sim::phase::complete;
        if (running || sim::flyby(world.flow) || world.flow==sim::phase::help)
            particles.tick_impact();
        // PC deviation: consume RNG but skip zero-speed bursts that stack all 15 sprites on the floor.
        if (world.block_top || events.relocated || (world.grounded && !events.impact) ||
            effects::sparks::impact_speed(world.speed)>0)
            particles.initial_drop=false;
        if (events.impact) {
            particles.hit(bursts.random, world.position, world.speed);
            if(particles.initial_drop && events.contact==27) particles.impact={};
        }
        for (unsigned i = 0; i < events.brake_sparks; ++i)
            particles.skid(bursts.random, events.brake_center, events.brake_heading, events.brake_speed);
        if (running)
            particles.tick_brake();
        if (events.turbo_cleared)
            particles.clear_turbo();
        // UpdateTurboParticles runs in the logic update and DrawActorParticles then adds one record
        // per draw while the ball's turbo flag is set and the marble is in play.
        if (running) {
            particles.tick_turbo();
            if (world.trail && !world.hidden() && world.flow != sim::phase::complete)
                particles.boost(bursts.random, world.position, world.heading, world.speed);
        }
        if (events.relocated)
            orbit = {};
        if (events.portal_burst)
            bursts.transport(layout.elements[layout.portals[world.endpoint]].center, 5.f, false, 4, 1500);
        if (events.shatter)
            bursts.spawn(world.position, true);
    }
    void spawn_breaks(const sim::World &world,const sim::TickEvents &events,const sim::board &board) noexcept {
        // DrawBlockActorModel starts the effect after this tick's particle update.
        auto &elements = sim::level(board, world).layout.elements;
        events.destroyed.for_each([&](unsigned slot) noexcept {
            auto &elem = elements[slot];
            unsigned char c = sim::is_block_kind(elem.kind) ? static_cast<unsigned char>(elem.kind - 1) : 3u;
            bursts.spawn(stage::enemy_kind(elem.kind) ? world.enemies[elem.enemy_index].position : elem.center, false, c);
        });
    }
    [[=hoshino::hot]] void advance_stage(const sim::World &world, const sim::TickEvents &events, const sim::board &board,
                       bool reset = false,bool team=false) noexcept {
        auto &layout = sim::level(board, world).layout;
        stage_rate = layout.environment_rate;
        advance(world, reset);
        animate_power(world);
        if (campaign::golf(world.goal.stage) && world.golf.player < golfers)
            golf_rolls[world.golf.player] = world.roll;
        if (world.flow == sim::phase::playing || sim::flyby(world.flow) || world.flow == sim::phase::help) {
            unsigned index = 0;
            for (auto &elem : layout.elements)
                if (sim::is_infuser_kind(elem.kind))
                    star_fx[index++].tick(bursts.random);
        }
        advance_marble(world,events,layout,sparks,contact,team?focus_slot:0,team);
        spawn_breaks(world,events,board);
    }
    // Co-op deviation: advance the shared environment once, and use solo
    // particle rules for every slot, independent of personal menu overlays.
    [[=hoshino::hot]] void advance_team(const online::pose &s, unsigned local, const sim::board &board,
                      unsigned tick, bool reset) noexcept {
        unsigned focus=s.alive(local) || !(s.active&~s.out)?local:std::countr_zero(s.active&~s.out);
        if(focus!=focus_slot) {
            std::swap(sparks,orbits[focus_slot]);
            std::swap(contact,partners_fx[focus_slot]);
            std::swap(sparks,orbits[focus]);
            std::swap(contact,partners_fx[focus]);
            focus_slot=focus;
        }
        auto &events=s.history[tick%8];
        auto w=s.world;
        // Golf has one active ball, always in record 0. The other records stay unused.
        bool golf=campaign::golf(w.goal.stage);
        s.balls[golf?0:focus].load(w);
        advance_stage(w,events[focus],board,reset,true);
        auto &layout=sim::level(board,w).layout;
        for(unsigned i=0;!golf && i<sim::players;++i) if(i!=focus && (s.active&(1u<<i))) {
            s.balls[i].load(w);
            if(s.alive(i) && (w.flow==sim::phase::playing || sim::flyby(w.flow) ||
               (w.flow==sim::phase::complete && w.result.age<=20) || w.flow==sim::phase::help))
                orbits[i].tick(w.position,w.orbit_radius);
            if(s.alive(i) || events[i].shatter)
                advance_marble(w,events[i],layout,orbits[i],partners_fx[i],i);
            spawn_breaks(w,events[i],board);
        }
    }
};
// Co-op deviation: when the displayed image is speculative, advance the
// checkpoint in place. Otherwise the display already holds confirmed state.
export struct effect_history {
    effect_state saved;
    bool speculative{};
    explicit effect_history(const effect_state &initial):saved(initial) {}
    [[=hoshino::hot]] effect_state &begin(effect_state &display,bool reset) noexcept {
        if(reset) {
            speculative=false;
            display.clear_effects();
        }
        return speculative?saved:display;
    }
    [[=hoshino::hot]] void present(effect_state &display,unsigned predictions) noexcept {
        if(speculative) display.copy_campaign(saved);
        else if(predictions) saved.copy_campaign(display);
        speculative=predictions!=0;
    }
};
export bool hybrid_supported(const device &gpu) noexcept {
    auto &caps=gpu.info().caps;
    return caps.supports_samples(4) && caps.sample_shading;
}
// A fixed composition supplies final transforms for a single draw. Ordinary
// frames interpolate the simulation and animate the backdrop in world_pass.
export struct still_view {
    struct rock_pose {
        stage::point center;
        effects::rotation rotation;
    };
    effects::view_basis camera;
    std::array<float,4> eye;
    unsigned stage_number, target_ms;
    effects::rotation background, belt, starfield;
    float belt_light;
    std::span<const rock_pose> rocks;
};
export inline device_config play_config() {
    // Capture hooks can crash on present with validation enabled. Validate offscreen.
    // Allow old and new 4K MSAA attachments to coexist during mode changes.
    return {.validation = false, .presentation = true, .image_bytes = 384ull << 20, .optional_gpu_timing=true};
}
// Open Vulkan while the loader verifies the pack and initializes input.
// No device handles escape the worker before join, including on early exit.
export class pending_device {
    std::optional<result<device>> opened;
    std::jthread worker{[this] { opened.emplace(device::open(play_config())); }};
public:
    pending_device()=default;
    pending_device(const pending_device &)=delete;
    result<device> take() {
        worker.join();
        return std::move(*opened);
    }
};
export struct renderer : effect_state {
    explicit renderer(const scene &s)
        : effect_state{.title_rate = s.title().environment_rate,
                       .tile = unsigned(s.status_icons[0].tiles.size()/2),
                       .demo = sim::start(s.demo),
                       .star_fx = std::vector<effects::star_orbit>(s.max_stars), .source = &s} {
        previous_demo = demo;
    }
    unique_buffer vertices{}, indices{};
    std::vector<unique_image> images;
    std::vector<texture_info> textures;
    unique_sampler sampler{},ui_sampler{};
    unsigned ui_slot{};
    unsigned sampler_slot{};
    std::uint64_t base{};
    // Only binary cutouts need per-sample coverage.
    std::array<unique_pipeline,8> pipelines{};
    struct world_pipelines {pipeline_handle masked{},blended{},opaque{},graded{};};
    world_pipelines ordinary{},hybrid{};
    unique_pipeline overlay{};
    format overlay_format{};
    bool multisampled{};
    unique_image depth{},intermediate{};
    unsigned color_slot{};
    bool filtering{};
    presentation_layout layout{};
    pipeline_handle resolve{};
    unsigned width{}, height{};
    format pixels{};
    miyu::overlay_renderer panels{};
    result<void> prepare_overlay(device &gpu,format f) {
        if(!ui_sampler) {
            ui_sampler=gpu.make(sampler_desc{.wrap=address::clamp})??;
            ui_slot=gpu.index(ui_sampler)??;
        }
        if(!overlay || overlay_format!=f) {
            overlay=gpu.make(pipeline_desc{hud_vert,hud_frag,f,{},true})??;
            overlay_format=f;
        }
        return {};
    }
    result<void> draw_movie(recorder &cmd,image_handle target,unsigned slot,unsigned w,unsigned h) {
        cmd.begin_rendering(target,{0,0,0,1})??;
        cmd.bind(overlay)??;
        float aspect = float(w) / h;
        auto viewport = viewport_scale(aspect);
        cmd.push(effects::scene_parameters{}, sizeof(constants));
        constants pc{};
        pc.image = slot;
        pc.sampler = ui_slot;
        pc.hud = draw_mode::sprite;
        pc.modulation[3] = 1;
        pc.projection = viewport;
        pc.model = {-1, -1, 2, 2};
        pc.eye = {0, 0, 1, 1};
        cmd.push(pc);
        cmd.draw(6);
        cmd.end_rendering();
        return {};
    }
    // Leave time for input and the next movie frame between transfers.
    struct campaign_upload {
        std::size_t geometry{};
        bool complete{};
        std::vector<image_upload> batch;
    };
    template<class Source> result<void> upload_step(device &gpu,Source &s,campaign_upload &progress) {
        constexpr bool cooked=std::same_as<std::remove_cvref_t<Source>,pack::PackView>;
        auto vs=std::as_bytes(std::span(s.vertices)),is=std::as_bytes(std::span(s.indices));
        auto &uploads=progress.batch;
        if(progress.complete) return {};
        if(!vertices) {
            vertices=gpu.make(buffer_desc{vs.size(),buffer_usage::storage|buffer_usage::copy_dest})??;
            indices=gpu.make(buffer_desc{is.size(),buffer_usage::index|buffer_usage::copy_dest})??;
            base=gpu.address(vertices)??;
            sampler=gpu.make(sampler_desc{.anisotropy=16})??;
            sampler_slot=gpu.index(sampler)??;
            textures.reserve(s.textures.size());
            images.reserve(s.textures.size());
        }
        constexpr std::size_t chunk=4u<<20;
        while(progress.geometry<vs.size()+is.size()) {
            bool vertex=progress.geometry<vs.size();
            auto offset=progress.geometry-(vertex?0:vs.size());
            auto bytes=(vertex?vs:is).subspan(offset);
            if constexpr(cooked) bytes=bytes.first(std::min(bytes.size(),chunk));
            gpu.upload(vertex?vertices:indices,bytes,offset)??;
            progress.geometry+=bytes.size();
            if constexpr(cooked) return {};
        }
        uploads.clear();
        uploads.reserve(cooked?32:s.textures.size());
        std::size_t bytes{};
        auto add=[&](texture_info tex,norma::bytes pixels,unsigned mips)->result<void> {
            auto h=gpu.make(image_desc{tex.w,tex.h,format::rgba8_unorm,
                                        image_usage::sampled | image_usage::copy_dest,mips})??;
            uploads.push_back({h,pixels,cooked});
            bytes+=pixels.size();
            tex.slot=gpu.index(h)??;
            textures.push_back(tex);
            images.push_back(std::move(h));
            return {};
        };
        while(images.size()<s.textures.size()) {
            auto &t=s.textures[images.size()];
            if constexpr(cooked)
                add({t.width,t.height,0,bool(t.world),bool(t.cutout),bool(t.opaque),bool(t.clear)},
                    t.pixels.slice(s.pixels),t.mips)??;
            else add(t,t.rgba,t.world_material?std::bit_width(std::max(t.w,t.h)):1u)??;
            if(cooked && (bytes>=chunk || uploads.size()>=32)) break;
        }
        if(!uploads.empty()) gpu.upload(uploads)??;
        if(images.size()!=s.textures.size()) return {};
        std::optional<unsigned> debug_atlas;
        if constexpr(cooked) debug_atlas=s.ui.front().index;
        else debug_atlas=s.debug_atlas;
        if(debug_atlas) {
            panels.atlas_slot=textures[*debug_atlas].slot;
            panels.atlas=std::move(images[*debug_atlas]);
        }
        progress.complete=true;
        return {};
    }
    template<class Source> result<void> upload(device &gpu,Source &&s,campaign_upload progress={}) {
        while(!progress.complete) upload_step(gpu,s,progress)??;
        return {};
    }
    result<void> resize(device &gpu,unsigned w,unsigned h,format f,save::display_options display={},
                        save::antialias aa=save::antialias::off) {
        auto next_layout=layout_for(w,h,display,aa);
        bool filter_mode=aa==save::antialias::edge;
        auto [sw,sh]=next_layout.scene;
        bool composite=filter_mode || sw!=w || sh!=h;
        bool msaa=aa==save::antialias::hybrid && !composite && hybrid_supported(gpu);
        unsigned samples=msaa?4u:1u;
        bool new_format=!ordinary.masked || pixels!=f;
        if(new_format) {
            const auto &v=vert;
            const auto &p=frag;
            const auto &n=frag_unmasked;
            const auto &opaque=frag_opaque;
            prepare_overlay(gpu,f)??;
            constexpr auto d=format::d32_sfloat;
            const pipeline_desc descs[]{{v,p,f,d,true},{v,n,f,d,true},
                                        {v,opaque,f,d,false},miyu::overlay_renderer::resolve_pipeline(f),
                                        // Full-rate shading only where alpha may kill a sample.
                                        {v,p,f,d,true,topology::triangle_list,4,true},
                                        {v,n,f,d,true,topology::triangle_list,4},
                                        {v,opaque,f,d,false,topology::triangle_list,4},
                                        {v,p,f,d,true,topology::triangle_list,4}};
            std::array<unique_pipeline,std::size(descs)> made{};
            unsigned count=hybrid_supported(gpu)?unsigned(made.size()):4u;
            for(unsigned i=0;i<count;++i) made[i]=gpu.make(descs[i])??;
            panels.widgets=gpu.make(miyu::overlay_renderer::widget_pipeline(f))??;
            ordinary={made[0],made[1],made[2],made[0]};resolve=made[3];
            hybrid={made[4],made[5],made[6],made[7]};
            pipelines=std::move(made);
            pixels=f;
            panels.glass={};
        }
        if(!depth || new_format || next_layout.scene!=layout.scene || msaa!=multisampled ||
           (composite || msaa)!=bool(intermediate)) {
            // Before recording, reclaim the old attachments in full. A late swapchain
            // change during acquire must retain any images referenced by this recorder.
            if(!gpu.recording() && (depth || intermediate)) {
                if(width!=w || height!=h) panels.glass={};
                intermediate.reset();
                depth.reset();
                gpu.reclaim()??;
            }
            auto next=gpu.make(image_desc{sw,sh,format::d32_sfloat,
                image_usage::depth_target,1,samples,true})??;
            intermediate = do -> result<unique_image> {
                unique_image color{};
                if(msaa)
                    color=gpu.make(image_desc{sw,sh,f,image_usage::color_target,1,samples,true})??;
                else if(composite) {
                    color=gpu.make(image_desc{sw,sh,f,image_usage::color_target|image_usage::sampled,1,1,true})??;
                    auto index=gpu.index(color)??;
                    color_slot=index;
                }
                do_return std::move(color);
            }??;
            depth=std::move(next);
            multisampled=msaa;
        }
        if(width!=w || height!=h) panels.glass={};
        width=w;height=h;layout=next_layout;filtering=filter_mode;
        return {};
    }

  private:
    // All borrows are scoped to one command recording. The projected camera
    // and constants cross the pass boundary unchanged, including key animation.
    struct draw_args {
        recorder &cmd;
        image_handle target;
        const scene &s;
        const sim::board &b;
        const sim::World &prev, &world;
        float alpha;
        const live::menu &ui;
        const live::connection *link;
        live::input *controls;
    };
    struct hud_setup {
        constants state;
        effects::view_basis camera;
        stage::point focus;
        bool title;
        unsigned world_number, stage_number, target_ms;
    };

    template<bool fixed>
    [[=hoshino::hot]] result<hud_setup> world_pass(const draw_args &args, const still_view *view) const noexcept;

    [[=hoshino::hot]] void golf_hud(const draw_args &args, const hud_setup &setup, float &anchor,
        auto &region, auto &anywhere, auto &sprite, auto &text, auto &panel,
        auto &draw_embedded, auto &draw_local_menu) const noexcept;

    [[=hoshino::hot]] result<void> hud_pass(const auto &args, hud_setup &setup) const noexcept;

  public:
    [[=hoshino::hot]] result<void> draw(recorder &cmd, image_handle target, const scene &s, const sim::board &b,
                      const sim::World &prev, const sim::World &world, float alpha, const live::menu &ui = {},
                      const live::connection *link=nullptr,
                      live::input *controls=nullptr) const noexcept;
    [[=hoshino::hot]] result<void> draw_still(recorder &cmd, image_handle target, const scene &s,
                      const sim::board &b, const sim::World &world, const live::menu &ui,
                      const still_view &view) const noexcept;
};
}
