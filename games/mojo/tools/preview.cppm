export module mojo.preview;
import std;
import hoshino;
import nangong;
import norma;
import aria;
import rio;
import rio.windows;
import mojo.render;
import mojo.video;
import mojo.pack;
import mojo.assets;
import mojo.stage;
import mojo.effects;
import mojo.input;
import mojo.coop;
import mojo.online;
import mojo.live;
import mojo.lobby;
import mojo.debug;
import mojo.save;
import mojo.snapshot;
import mojo.png;
export import mojo.preview_scenes;

namespace mojo::render {
using namespace aria;
result<void> offscreen(device &gpu, renderer &r, const scene &s, const sim::board &b, const norma::path &output,
                       preview_scene mode, const snapshot::observation *ref, unsigned start_stage = 0, debug::selector *debug_ui = nullptr, preview_size size={},unsigned move_ticks=0) {
    auto [wide, warmup] = preview_entries[unsigned(mode)].settings;
    unsigned width = wide ? 1280 : 640, height = wide ? 720 : 480;
    if(size.width) {width=size.width;height=size.height;}
    else if(lobby_preview(mode) || options_preview(mode)) {width=1920;height=1080;}
    save::display_options display{};
    if(mode==preview_scene::scaled) {display.width=width/2;display.height=height/2;}
    r.resize(gpu,width,height,format::rgba8_unorm,display,
        mode==preview_scene::aa?save::antialias::edge:
        mode==preview_scene::ssaa?save::antialias::ssaa:
        (mode==preview_scene::msaa || mode==preview_scene::key_use)?save::antialias::hybrid:save::antialias::off)??;
    auto image = gpu.make(image_desc{width, height, format::rgba8_unorm,
                                       image_usage::color_target | image_usage::copy_source,1,1,true})??;
    auto buffer =
        gpu.make(buffer_desc{width * height * 4, buffer_usage::copy_dest, memory_use::readback})??;
    if(mode>=preview_scene::golf_setup && mode<=preview_scene::golf_swing)
        start_stage=campaign::board_index(campaign::golf_world,1);
    auto w = sim::start(b, start_stage);
    sim::TickEvents e{};
    if (!ref && warmup)
        for (unsigned i = 0; i < (move_ticks?move_ticks:1307); ++i) {
            auto before = w.flow;
            input_packet pad{};
            if(move_ticks) pad.axes[1]=0;
            sim::step(w,b,pad,e);
            r.advance_stage(w, e, b, before == sim::phase::closing && w.flow == sim::phase::opening);
        }
    live::menu menu{};
    menu.settings.hybrid_available=hybrid_supported(gpu);
    if(mode==preview_scene::options_device || mode==preview_scene::options_output || mode==preview_scene::options_audio) {
        rio::wasapi::endpoints devices{};
        for(auto id:{L"first",L"second"}) {
            auto &device=devices.list.emplace_back();
            device.key=rio::wasapi::identify_endpoint(id);
            std::ranges::copy(L"Écouteurs — Наушники (USB Audio Interface, Surround)",device.name.begin());
        }
        if(mode!=preview_scene::options_audio) menu.prefs.endpoint=devices.list[1].key;
        menu.settings.devices(devices);
        menu.settings.label_image=r.panels.prepare_labels(gpu,menu.settings.outputs)??;
    }
    auto cmd = gpu.record()??;
    match (mode) {
        case preview_scene::key_pickup or preview_scene::key_use => {
            w.goal.key_hud_mode=mode==preview_scene::key_use?3:1;
            w.goal.key_hud_t=.5f;
        }
        case preview_scene::stage_idle or preview_scene::wide or preview_scene::debug or preview_scene::aa or preview_scene::ssaa or preview_scene::msaa or preview_scene::scaled => {}
        case preview_scene::infuser or preview_scene::change => {
            auto &elements = sim::level(b, w).layout.elements;
            auto star = std::ranges::find_if(elements, [](auto &item) {
                return sim::is_infuser_kind(item.kind) && item.kind != 17;
            });
            if (star == elements.end())
                return fail(error::argument, 0, "Choose a board with a non-red infuser");
            // Diagnostic framing only. Both modes use the live orbit and material batches.
            for (unsigned i = 0; i < 60; ++i)
                r.advance_stage(w, {}, b);
            w.position = star->center;
            w.position.z += 32;
            if (mode == preview_scene::change) {
                for (unsigned i = 0; i < 35; ++i) {
                    sim::step(w, b, {}, e);
                    r.advance_stage(w, e, b);
                }
                if (!w.color_changing)
                    return fail(error::argument, 0, "Color transition did not start");
            } else
                w.position.x += 130;
            w.follow = star->center;
            w.zoom = 430;
        }
        case preview_scene::retry or preview_scene::retry_wipe => {
            auto tick = [&](unsigned keys) {
                sim::step(w, b, {keys, keys & ~w.prior, w.prior & ~keys}, e);
                r.advance_stage(w, e, b, e.restarted);
            };
            for (unsigned i = 0; i < 90; ++i)
                tick(0);
            auto tap = [&](unsigned key) {
                tick(key);
                tick(0);
            };
            tap(8);
            for (unsigned i = 0; i < pause_menu::retry; ++i)
                tap(64);
            tap(pad::cross);
            if (w.flow != sim::phase::confirm)
                return fail(error::argument, 0, "Retry confirmation unavailable");
            if (mode == preview_scene::retry_wipe) {
                tap(pad::cross);
                for (unsigned i = 0; i < 60; ++i)
                    tick(0);
                if (w.flow != sim::phase::retry_open)
                    return fail(error::argument, 0, "Retry wipe unavailable");
            }
        }
        case preview_scene::game_over => {
            for (unsigned i = 0; i < sim::energy_state::capacity / sim::increment + 111; ++i) {
                sim::step(w, b, {}, e);
                r.advance_stage(w, e, b);
            }
            if (w.flow != sim::phase::game_over)
                return fail(error::argument, 0, "Energy did not expire in preview");
        }
        case preview_scene::block_break => {
            // Exercise the real collision path and stop nine updates after the first impact.
            unsigned first = 0;
            for (unsigned i = 1; i <= 180; ++i) {
                input_packet pad{};
                pad.axes[1] = 0;
                sim::step(w, b, pad, e);
                r.advance_stage(w, e, b);
                if (e.destroyed && !first)
                    first = i;
                if (first && i == first + 9)
                    break;
            }
            if (!first || first > 171 || !r.bursts.size())
                return fail(error::argument, 0, "No block contact in preview");
        }
        case preview_scene::pause => { w.flow = sim::phase::paused; }
        case preview_scene::pause_host or preview_scene::pause_guest => {
            // Co-op deviation: preview each private pause layout without a connection.
            menu.room.owner=mode==preview_scene::pause_host;
            menu.room.local_menu=!menu.room.owner;
            menu.room.screen=live::lobby::playing;
            w.flow=menu.room.owner?sim::phase::paused:sim::phase::playing;
        }
        case preview_scene::quit => {w.flow=sim::phase::quitting;}
        case preview_scene::ball_select => {
            w.flow=sim::phase::ball_select;w.mods.bonus=1;w.selection=0;
        }
        case preview_scene::golf_setup or preview_scene::golf_tee or preview_scene::golf_pause or
             preview_scene::golf_card or preview_scene::golf_swing => {
            w.flow=mode==preview_scene::golf_setup?sim::phase::golf_setup:
                   mode==preview_scene::golf_card?sim::phase::golf_card:sim::phase::playing;
            w.golf.players=4;w.mods.elapsed=0;
            w.golf.paused=mode==preview_scene::golf_pause;
            w.golf.placed=mode==preview_scene::golf_swing;
            w.golf.meter=50;
            if(mode==preview_scene::golf_card) for(auto &row:w.golf.scores) std::ranges::fill(row,3);
        }
        case preview_scene::infuser_select => {
            w.result.bonus = sim::bonus_bit_for(sim::red);
            w.flow = sim::phase::infuser_select;
        }
        case preview_scene::complete or preview_scene::transport or preview_scene::reward or preview_scene::records => {
            w.flow = sim::phase::complete;
            w.goal.count = {};
            w.origin_z = w.position.z;
            if (mode == preview_scene::reward)
                w.ms = 8432;
            for (unsigned i = 0; i < 500; ++i) {
                sim::step(w, b, {}, e);
                r.advance_stage(w, e, b);
                if ((mode == preview_scene::complete && w.result.step == sim::result_step::departure) ||
                    (mode == preview_scene::transport && w.result.age == 34) ||
                    (mode == preview_scene::records && w.result.step == sim::result_step::times) ||
                    (mode == preview_scene::reward && w.result.step == sim::result_step::reward && w.result.delay == 1))
                    break;
                if (i == 499)
                    return fail(error::argument, 0, "Clear sequence did not reach preview");
            }
            auto &blocks = sim::level(b, w).layout.elements;
            for (unsigned i = 0; i < blocks.size(); ++i)
                if (sim::is_block_kind(blocks[i].kind))
                    w.broken.set(i);
        }
        case preview_scene::help if (campaign::golf(start_stage)) => {
            if (s.help_lines[start_stage][0].empty())
                return fail(error::argument,0,"No Golf help for this hole");
            w.mods.elapsed=300;
        }
        case preview_scene::world_entry or preview_scene::stage_entry or preview_scene::approach or preview_scene::help => {
            w.flow = sim::phase::title;
            sim::step(w, b, {pad::cross, pad::cross}, e);
            r.advance(w, true);
            auto target = mode == preview_scene::world_entry ? sim::phase::world_hold : sim::phase::stage_hold;
            for (unsigned i = 0; i < 320 && w.flow != target; ++i) {
                auto before = w.flow;
                sim::step(w, b, {}, e);
                r.advance_stage(w, e, b, before == sim::phase::closing && w.flow == sim::phase::opening);
            }
            if (w.flow != target)
                return fail(error::argument, 0, "Entry did not reach overlay");
            if (mode == preview_scene::approach || mode == preview_scene::help) {
                sim::step(w, b, {pad::cross, pad::cross}, e);
                r.advance(w);
                for (unsigned i = 0; i < (mode == preview_scene::help ? 67 : 34); ++i) {
                    auto before = w.flow;
                    sim::step(w, b, {}, e);
                    r.advance_stage(w, e, b, before == sim::phase::closing && w.flow == sim::phase::opening);
                }
            }
        }
        case preview_scene::title or
            preview_scene::lobby_host or
            preview_scene::lobby_empty or
            preview_scene::lobby_registering or
            preview_scene::lobby_waiting or
            preview_scene::lobby_ready or
            preview_scene::lobby_join or
            preview_scene::lobby_connecting or
            preview_scene::lobby_admitted or
            preview_scene::lobby_error or
            preview_scene::lobby_failed => {
            if(lobby_preview(mode)) {
                // Co-op deviation: synthetic slots and peer status for offline review.
                using enum preview_scene;
                auto &room=menu.room;
                room.owner=mode<lobby_join || mode==lobby_failed;
                room.screen=mode==lobby_host || mode==lobby_empty?live::lobby::host:
                    mode==lobby_connecting?live::lobby::connecting:mode==lobby_admitted?live::lobby::admitted:
                    room.owner?live::lobby::waiting:live::lobby::join;
                if(mode!=lobby_empty) {
                    menu.occupied=(1u<<save::slots)|13;
                    menu.stages[save::slots]=28;menu.stages[0]=15;menu.stages[2]=9;
                    room.selected={live::choice::slot,save::slots};
                }
                room.link=mode==lobby_registering?online::status::registering:
                    mode==lobby_failed?online::status::failed:online::status::waiting;
                if(mode==lobby_ready || mode==lobby_admitted) room.status(online::status::connected);
                if(mode==lobby_error || mode==lobby_failed) {room.error="Host timeout";room.retryable=true;}
            }
            w = sim::start(b);
            w.flow = sim::phase::title;
            r.advance(w,true);
            // The menu snapshot has 4,405 controller records left before -1.
            for (unsigned i=1;i<sim::title_checkpoint;++i) r.advance(w);
        }
        case preview_scene::files or preview_scene::overwrite or preview_scene::delete_file => {
            w.flow=sim::phase::paused;
            menu.visible=mode==preview_scene::files?live::page::slots:live::page::confirm;
            menu.op=mode==preview_scene::delete_file?save::action::erase:save::action::write;
            menu.occupied=3|(1u<<save::slots);
            menu.stages[0]=15;menu.stages[save::slots]=28;
            std::ranges::copy("12/15/2026  11:59",menu.dates[0].begin());
        }
        case preview_scene::options or preview_scene::options_device or preview_scene::options_graphics or preview_scene::options_audio or
             preview_scene::options_mode or preview_scene::options_resolution or preview_scene::options_rate or
             preview_scene::options_aa or preview_scene::options_output or
             preview_scene::options_gameplay or preview_scene::options_confirm => {
            w.flow=sim::phase::paused;
            menu.open_options();
            if(mode==preview_scene::options_confirm) {
                menu.settings.transition=live::change::confirm;menu.settings.seconds=15;
            } else if(mode>=preview_scene::options_mode) {
                nangong::window::monitor_info monitor{};
                monitor.desktop.width=monitor.work_width=1920;
                monitor.desktop.height=monitor.work_height=1080;
                monitor.frame={16,40};
                menu.settings.displays.refresh(monitor);
                if(mode==preview_scene::options_resolution) {
                    menu.adjust(pc::right);menu.option=1;
                } else if(mode==preview_scene::options_rate) {
                    menu.prefs.framerate=save::limit(144);menu.option=3;
                } else if(mode==preview_scene::options_aa) menu.category(1);
                else if(mode==preview_scene::options_output) menu.category(2);
                menu.open_list();
            } else menu.category(mode==preview_scene::options_device?2:unsigned(mode)-unsigned(preview_scene::options));
        }
    }
    if (ref) {
        w.energy.spent = ref->spent;
        w.energy.entry_spent = ref->entry_spent;
        w.used = ref->used;
        w.position = ref->ball;
        w.velocity = ref->velocity;
        w.ms = ref->ms;
        if (ref->group != 52)
            w.goal.stage = (unsigned char)(ref->level - 1);
        w.goal.count = {};
        w.goal.count[sim::red] = (unsigned char)ref->red;
        w.goal.count[sim::ice] = (unsigned char)ref->ice;
        w.breaking = {};
        std::ranges::copy(ref->breaking, w.breaking.begin());
        w.flow = ref->group == 52 ? sim::phase::title
                 : !ref->controls ? sim::phase::paused
                 : ref->complete  ? sim::phase::complete
                                  : sim::phase::playing;
        auto &elements = ref->group == 52 ? s.title().elements : sim::level(b, w).layout.elements;
        if (elements.size() > sim::max_elements)
            return fail(error::argument, 0, "Stage element count");
        for (unsigned i = 0; i < elements.size(); ++i)
            if (!std::ranges::contains(ref->surviving, i))
                w.broken.set(i);

        // Only the offline adapter knows the game's original actor callbacks.
        std::vector<still_view::rock_pose> rocks;
        for (auto &a : ref->list) {
            if (a.draw == 0x252310) w.roll = a.rotation;
            if (a.draw == 0x248a30) rocks.push_back({a.center, a.rotation});
        }
        r.sparks = ref->sparks;
        r.bursts = ref->bursts;
        std::ranges::copy_n(ref->stars.begin(), std::min(ref->stars.size(), r.star_fx.size()), r.star_fx.begin());
        still_view view{
            effects::view_basis::from(ref->yaw, ref->roll, ref->pitch),
            {ref->camera.x, ref->camera.y, ref->camera.z, ref->zoom},
            ref->level, 1000 * ref->target,
            effects::axis_angle({0,0,1}, ref->environment_angles.x), ref->belt,
            effects::axis_angle({0,0,1}, ref->environment_angles.z + 2.f),
            ref->environment_angles.y, rocks};
        r.draw_still(cmd, image, s, b, w, menu, view)??;
    } else {
        r.draw(cmd, image, s, b, w, w, 1, menu)??;
        if (debug_ui) {
            if (options_preview(mode)) mojo::ui::draw_options(*debug_ui, menu, width, height, .2f);
            else if (lobby_preview(mode)) mojo::ui::draw_lobby(*debug_ui, menu, width, height, .2f);
            else {
                bool open = true;
                menu.prefs.fps = 1;
                for (unsigned i = 0; i < 30; ++i)
                    debug_ui->update(open, width, height, 1.f / 60, 0, 0, false, w.goal.stage,
                                     w.result.bonus, w.mods.bonus, w.selected, false, false, menu.prefs);
            }
            debug_ui->record(cmd, image, r.panels.glass_backdrop(gpu,r.width,r.height,r.pixels)??, r.panels.widgets, r.panels.parameters(r.ui_slot))??;
        }
    }
    cmd.copy(image, buffer)??;
    auto ticket = gpu.submit(std::move(cmd))??;
    gpu.wait(ticket)??;
    auto mapped = gpu.map(buffer)??;
    auto png = mojo::png::encode(width, height, mapped.first(width * height * 4));
    if (!png || !hoshino::win32::publish_file(output, *png, false))
        return fail(error::argument, 0, "PNG destination (must be new)");
    return {};
}
// No window, audio or readback. Include completion of the first GPU frame.
export int startup_bench(const norma::path &path) {
    using clock=std::chrono::steady_clock;
    auto start=clock::now(),last=start;
    auto mark=[&](std::string_view phase) {
        auto now=clock::now();
        std::print("{} {:.2f} ms  ",phase,std::chrono::duration<double,std::milli>(now-last).count());
        last=now;
    };
    pack::mounted_pack mounted;
    auto file=pack::mounted_pack::open(path);
    if(!file) return 1;
    pending_device opening;
    if(!mounted.mount(std::move(*file))) return 1;
    mark("mount");
    // Include controller initialization in case enumeration ever blocks launch again.
    auto controls=std::make_unique<live::input>();
    mark("controller startup");
    auto gpu=opening.take();
    if(!gpu) return 1;
    mark("remaining Vulkan");
    renderer r(mounted.content.scene);
    auto &data=mounted.content.data;
    constexpr auto f=format::bgra8_unorm;
    auto target=gpu->make(image_desc{1920,1080,f,image_usage::color_target,1,1,true});
    auto texture=gpu->make(image_desc{640,448,format::rgba8_unorm,image_usage::sampled|image_usage::copy_dest});
    if(!target || !texture) return 1;
    auto slot=gpu->index(*texture);
    if(!slot) return 1;
    auto &entry=data.movies.front();
    struct {norma::bytes stream;unsigned expected;} movie{entry.video.slice(data.video),entry.expected};
    using video::signal;
    auto status=video::decoder{}.run(movie,[&](unsigned,norma::bytes pixels) {
        mark("decode + targets");
        if(!gpu->upload(*texture,pixels)) return signal::failed;
        auto cmd=gpu->record();
        if(!cmd || !r.prepare_overlay(*gpu,f)) return signal::failed;
        mark("upload + pipelines");
        if(!r.draw_movie(*cmd,*target,*slot,1920,1080)) return signal::failed;
        auto frame=gpu->submit(std::move(*cmd));
        if(!frame || !gpu->wait(*frame)) return signal::failed;
        mark("draw");
        std::println("total {:.2f} ms",std::chrono::duration<double,std::milli>(last-start).count());
        return signal::skip;
    });
    if(status!=signal::skip) return 1;
    renderer::campaign_upload progress;
    double longest{};
    while(!progress.complete) {
        auto from=clock::now();
        if(!r.upload_step(*gpu,data,progress)) return 1;
        longest=std::max(longest,std::chrono::duration<double,std::milli>(clock::now()-from).count());
    }
    if(!gpu->wait(gpu->submitted())) return 1;
    mark("campaign");
    std::print("longest batch {:.2f} ms  ",longest);
    auto &board=mounted.content.board;
    auto world=sim::start(board,0);
    world.flow=sim::phase::title;
    r.advance(world,true);
    live::menu menu{};
    if(!r.resize(*gpu,1920,1080,f)) return 1;
    auto cmd=gpu->record();
    if(!cmd || !r.draw(*cmd,*target,mounted.content.scene,board,world,world,1,menu)) return 1;
    auto title=gpu->submit(std::move(*cmd));
    if(!title || !gpu->wait(*title)) return 1;
    mark("title");
    std::println("total without playback {:.2f} ms",std::chrono::duration<double,std::milli>(last-start).count());
    return 0;
}

export int frame_bench(const norma::path &image, unsigned frames = 600) {
    auto src = assets::DiscAssetSource::open(image);
    if (!src)
        return 1;
    sim::board title;
    auto board = sim::board::open(*src,&title);
    if (!board)
        return 1;
    scene s;
    if (!s.load(*src, *board, std::move(title)))
        return 1;
    debug::selector selector;
    s.make_emblem();
    if(!s.prepare_debug(selector)) return 1;
    auto gpu = device::open({.image_bytes = 384ull << 20, .measure_gpu = true});
    if (!gpu) {
        std::println("Vulkan init failed {}", gpu.error().where);
        return 1;
    }
    renderer r(s);
    if (!r.upload(*gpu,std::move(s.pending)))
        return 1;
    struct scenario {
        const char *name;
        unsigned stage;
        bool title, meter, help{};
        save::antialias aa{};
        bool scale{},options{};
    };
    constexpr scenario scenarios[]{{"title replay", 0, true, false},
                                   {"stage 1-1", 0, false, false},
                                   {"stage 1-1 help", 0, false, false, true},
                                   {"stage 5-3", campaign::board_index(5, 3), false, false},
                                   {"stage 1-1 + FPS meter", 0, false, true},
                                   {"stage 1-1 + Edge AA",0,false,false,false,save::antialias::edge},
                                   {"stage 1-1 + Hybrid MSAA",0,false,false,false,save::antialias::hybrid},
                                   {"stage 1-1 + 4x SSAA",0,false,false,false,save::antialias::ssaa},
                                   {"stage 1-1 scaled",0,false,false,false,{},true},
                                   {"stage 1-1 + Options",0,false,false,false,{},false,true}};
    auto percentile = [](std::vector<double> v, double p) {
        auto at = v.begin() + std::ptrdiff_t(p * double(v.size() - 1));
        std::ranges::nth_element(v, at);
        return *at;
    };
    std::println("{}   {} frames per row", gpu->info().label(), frames);
    std::println("{:<24} {:>9} {:>11} {:>11} {:>11} {:>11} {:>11}", "scene", "size", "cpu p50 us", "cpu p99 us",
                 "gpu p50 us", "gpu p99 us", "piped fps");
    auto run = [&](unsigned width, unsigned height) -> result<void> {
        r.resize(*gpu, width, height, format::bgra8_unorm)??;
        auto target = gpu->make(
            image_desc{width, height, format::bgra8_unorm, image_usage::color_target | image_usage::copy_source,1,1,true})??;
        for (auto &sc : scenarios) {
            if(sc.aa==save::antialias::hybrid && !hybrid_supported(*gpu)) continue;
            save::display_options display{};
            live::menu menu{};
            if(sc.options) menu.open_options();
            if(sc.scale) {display.width=width/2;display.height=height/2;}
            r.resize(*gpu,width,height,format::bgra8_unorm,display,sc.aa)??;
            auto w = sim::start(*board, sc.stage);
            sim::TickEvents e{};
            if (sc.title) {
                w.flow = sim::phase::title;
                r.advance(w, true);
            } else
                for (unsigned i = 0; i < 1307; ++i) {
                    auto before = w.flow;
                    sim::step(w, *board, {}, e);
                    r.advance_stage(w, e, *board, before == sim::phase::closing && w.flow == sim::phase::opening);
                }
            if(sc.help) w.flow=sim::phase::help;
            menu.prefs.fps = sc.meter;
            bool closed = false;
            std::vector<double> cpu, gpu_us;
            // At 1 ms per frame allow both the 180 ms fade and the first
            // 250 ms meter refresh to complete before collecting samples.
            unsigned warmup = sc.meter ? 260u : 60u;
            cpu.reserve(std::max(frames, warmup));
            gpu_us.reserve(frames);
            auto frame = [&]() -> result<ticket> {
                if (sc.title)
                    r.advance(w);
                auto start = hoshino::clock::qpc();
                auto cmd = gpu->record()??;
                r.draw(cmd,target,s,*board,w,w,1,menu)??;
                if(sc.meter || sc.options) {
                    selector.update(closed, width, height, 1.f / 1000, 0, 0, false, w.goal.stage, w.result.bonus,
                                    w.mods.bonus, w.selected, false, false, menu.prefs);
                    if(sc.options) mojo::ui::draw_options(selector,menu,width,height,.016f);
                    selector.record(cmd,target,sc.options?r.panels.glass_backdrop(*gpu,r.width,r.height,r.pixels)??:nullptr, r.panels.widgets, r.panels.parameters(r.ui_slot))??;
                }
                auto recorded = hoshino::clock::qpc();
                auto t = gpu->submit(std::move(cmd))??;
                cpu.push_back(double(recorded - start) * 1e6 / double(hoshino::clock::qpc_frequency()));
                return t;
            };
            for (unsigned i = 0; i < warmup; ++i)
                gpu->wait(frame()??)??;
            cpu.clear();
            for (unsigned i = 0; i < frames; ++i) {
                auto t = frame()??;
                gpu->wait(t)??;
                gpu_us.push_back(gpu->gpu_nanoseconds(t)?? / 1000);
            }
            auto cpu_serial = cpu;
            auto begin = hoshino::clock::qpc();
            ticket last{};
            for (unsigned i = 0; i < frames; ++i)
                last = frame()??;
            gpu->wait(last)??;
            double seconds = double(hoshino::clock::qpc() - begin) / double(hoshino::clock::qpc_frequency());
            char size[16]{};
            std::format_to_n(size, 15, "{}x{}", width, height);
            std::println("{:<24} {:>9} {:>11.1f} {:>11.1f} {:>11.1f} {:>11.1f} {:>11.0f}", sc.name, size,
                         percentile(cpu_serial, .5), percentile(cpu_serial, .99), percentile(gpu_us, .5),
                         percentile(gpu_us, .99), frames / seconds);
        }
        return {};
    };
    auto status = run(1280, 720);
    if(status) status=run(1920,1080);
    if(status) status=run(2560,1440);
    if(status) status=run(3840,2160);
    if (status)
        status = gpu->wait(gpu->submitted());
    if (!status) {
        std::println("Frame bench failed {}", status.error().where);
        return 1;
    }
    return 0;
}
export int preview(const norma::path &image, const norma::path &output, preview_scene mode = preview_scene::stage_idle,
                   const norma::path &file = {}, unsigned start_stage = 0, preview_size size={},unsigned move_ticks=0) {
    using clock=std::chrono::steady_clock;
    auto start=clock::now();
    std::optional<snapshot::observation> ref;
    std::optional<pack::mounted_pack> mounted;
    sim::board decoded{{}};
    scene original;
    std::optional<debug::selector> debug_ui;
    if(mode==preview_scene::debug || lobby_preview(mode) || options_preview(mode)) debug_ui.emplace();
    if(image.extension()==L".aod") {
        if(!file.empty() || !mounted.emplace().mount(image)) return 1;
        if(debug_ui) mounted->content.data.ui.front().restore(*debug_ui);
    } else {
        auto src=assets::DiscAssetSource::open(image);
        if(!src) return 1;
        sim::board title;
        auto levels=sim::board::open(*src,&title);
        if(!levels) return 1;
        decoded=std::move(*levels);
        if(!file.empty()) {
            auto state=snapshot::load(*src,file);
            if(!state) {
                std::println("Invalid reference at {}",state.error().at);
                return 1;
            }
            ref=std::move(*state);
        }
        auto loaded=original.load(*src,decoded,std::move(title));
        if(!loaded) {
            std::println("Mesh or texture error at {}",loaded.error().at);
            return 1;
        }
        original.make_emblem();
        if(debug_ui && !original.prepare_debug(*debug_ui)) return 1;
    }
    const auto &s=mounted?mounted->content.scene:original;
    const auto &board=mounted?mounted->content.board:decoded;
    auto loaded=clock::now();
    auto readback=std::max(16ull<<20,4ull*size.width*size.height);
    auto gpu = device::open({.validation = true, .image_bytes = 384ull << 20,.readback_bytes=readback});
    if (!gpu) {
        std::println("Vulkan init failed {}", gpu.error().where);
        return 1;
    }
    renderer r(s);
    auto before=clock::now();
    auto status=mounted?r.upload(*gpu,std::as_const(mounted->content.data)):r.upload(*gpu,std::move(original.pending));
    auto uploaded=clock::now();
    if (status)
        status = offscreen(*gpu, r, s, board, output, mode, ref ? &*ref : nullptr, start_stage, debug_ui ? &*debug_ui : nullptr,size,move_ticks);
    if (!status)
        std::println("Render failure {}", status.error().where);
    using ms=std::chrono::duration<double,std::milli>;
    std::println("Assets {:.3f} ms   upload submission {:.3f} ms   offscreen total {:.3f} ms",
                 ms(loaded-start).count(),ms(uploaded-before).count(),ms(clock::now()-start).count());
    auto v = gpu->validation();
    std::println("{}   {} textures   {} validation errors {} warnings {}", gpu->info().label(), r.textures.size(),
                 v.errors, v.warnings, v.first.data());
    return !status || v.errors || v.warnings;
}
}
