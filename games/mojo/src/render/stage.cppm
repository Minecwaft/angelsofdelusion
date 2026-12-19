export module mojo.render;
import std;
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
import shell;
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
export import :scene;
export import :draw;

export namespace mojo::render {
int play(const norma::path &image, const norma::path &root);
}

module :private;

namespace mojo::render {
using namespace aria;
// PlayVideo (22fe00). A skip during the first logo bypasses both.
enum class playback_error { failed };
using startup_error = std::variant<aria::failure, norma::failure, rio::failure, playback_error>;
hoshino::result<void,startup_error> startup(const pack::assets_view &src, device &gpu, surface &view, renderer &r, nangong::window &window,
             live::input &controls, unsigned &prior,const save::preferences &prefs) {
    auto texture =
        gpu.make(image_desc{640, 448, format::rgba8_unorm, image_usage::sampled | image_usage::copy_dest})??;
    auto slot = gpu.index(texture)??;
    using video::signal;
    renderer::campaign_upload progress;
    ticket last_movie_frame{};
    for (unsigned id : {3800u, 3801u}) {
        auto &record=src.data.movies[id-3800];
        struct intro_view {
            norma::bytes stream;
            std::span<const std::int16_t> pcm;
            unsigned rate,expected;
        } movie{record.video.slice(src.data.video),record.pcm.slice(src.data.dialogue),record.rate,record.expected};
        auto audio = std::make_unique<live::audio_session>();
        audio->intro(movie.pcm,movie.rate,prefs)??;
        auto origin = std::uint64_t(hoshino::clock::qpc());
        auto freq = std::uint64_t(hoshino::clock::qpc_frequency());
        auto wait = [&](unsigned frame) {
            auto due = origin + frame * 1001ull * freq / 30000;
            for (;;) {
                window.pump([]() noexcept {});
                auto now = std::uint64_t(hoshino::clock::qpc());
                auto size=window.client_size();
                if(!size) return signal::failed;
                controls.layout.begin(id,size->width,size->height,1,1);
                controls.layout.add(0,0,640,448);
                auto pad = controls.collect(now, prior);
                if(controls.layout.take(now,freq)) pad.pressed|=pc::accept;
                prior = pad.held;
                if (controls.failed)
                    return signal::failed;
                if (controls.quit || (pad.pressed & (8 | pad::cross)))
                    return signal::skip;
                if (now >= due)
                    return signal::next;
                if(last_movie_frame && !progress.complete && due-now>freq/100) {
                    if(!r.upload_step(gpu,src.data,progress)) return signal::failed;
                    continue;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        };
        auto status = video::decoder{}.run(movie, [&](unsigned frame, norma::bytes data) {
            auto ready = wait(frame);
            if (ready != signal::next)
                return ready;
            if ((last_movie_frame && !gpu.wait(last_movie_frame)) || !gpu.upload(texture, data))
                return signal::failed;
            auto cmd = gpu.record();
            if (!cmd)
                return signal::failed;
            auto target = view.acquire(*cmd);
            if (!target)
                return signal::failed;
            if (*target) {
                auto size = view.status();
                if (!r.prepare_overlay(gpu,size.pixels) ||
                    !r.draw_movie(*cmd,*target,slot,size.width,size.height))
                    return signal::failed;
            }
            auto shown = view.present(std::move(*cmd));
            if (!shown) return signal::failed;
            last_movie_frame = *shown;
            return signal::next;
        });
        if (status == signal::next)
            status = wait(movie.expected);
        if(status==signal::failed) return std::unexpected(playback_error::failed);
        if(status==signal::skip) break;
    }
    // A skip can arrive before frame zero or partway through either buffer.
    if(!controls.quit) r.upload(gpu,src.data,std::move(progress))??;
    return {};
}
int play(const norma::path &image, const norma::path &root) {
    const bool logging=doro::start().has_value();
    defer { if(logging) (void)doro::stop(); };
    pack::mounted_pack mounted;
    auto file=pack::mounted_pack::open(image);
    if(!file) {
        std::println("mojo.aod  {}",hoshino::reflection::enum_name(file.error()));
        return 1;
    }
    pending_device opening;
    if(auto result=mounted.mount(std::move(*file)); !result) {
        std::println("mojo.aod  {}",hoshino::reflection::enum_name(result.error()));
        return 1;
    }
    const auto &src=mounted.content;
    const auto *board=&src.board;
    const auto &s=src.scene;
    auto controls = std::make_unique<live::input>();
    if(!controls->raw.start()) return 1;
    live::menu ui;
    auto options=save::store{root}.execute({save::action::read_settings});
    if(options) ui.prefs=options->options;
    else std::println("Settings unavailable, using defaults");
    live::background_saves saves;
    // Older settings could lower the render resolution in borderless.
    // Borderless now always follows the desktop, even after migration.
    if(ui.prefs.mode==save::window_mode::borderless) ui.prefs.width=ui.prefs.height=0;
    auto gpu = opening.take();
    if (!gpu) {
        std::println("Vulkan initialization failed {}", gpu.error().where);
        return 1;
    }
    renderer r(s);
    // InitRandomNumbers 21e170 packs day, hour, minute and second. Use UTC
    // on PC and seed only presentation at startup. Offline previews stay fixed.
    using namespace std::chrono;
    auto now = floor<seconds>(system_clock::now());
    auto date = floor<days>(now);
    hh_mm_ss time{now - date};
    r.bursts.random.state = (unsigned(year_month_day{date}.day()) << 24) | (unsigned(time.hours().count()) << 16) |
                            (unsigned(time.minutes().count()) << 8) | unsigned(time.seconds().count());
    debug::selector selector;
    src.data.ui.front().restore(selector);
    ui.settings.hybrid_available=hybrid_supported(*gpu);
    if(!ui.settings.hybrid_available && ui.prefs.aa==save::antialias::hybrid)
        ui.prefs.aa=save::antialias::off;
    auto &settings=ui.settings;
    auto &catalog=settings.displays;
    nangong::window window;
    window.keyboard_messages(true);
    window.pointer_messages(true);
    if(!window.open(L"Mojo!",640,480,nangong::sink::bind(*controls),false)) return 1;
    auto monitor=window.monitor();
    if(!monitor) return 1;
    catalog.refresh(*monitor);
    auto initial_display=ui.prefs.display();
    if(!shell::display_controller::place(window,catalog,initial_display)) return 1;
    ui.prefs.apply(initial_display);
    saves.saved=ui.prefs;
    // PS2 source and output are display-encoded. An sRGB swapchain would encode them twice.
    const auto handles = window.surface();
    // Both modes own their pacing. Waiting for the previous present here would serialize mailbox.
    auto view = surface::create(*gpu, handles, {.mode = present_mode::mailbox, .srgb = false, .present_timeout_ns = 0});
    if (!view)
        return 1;
    if (!ui.prefs.vsync)
        view->set_mode(live::presentation_mode(false, view->supports(present_mode::mailbox), false,
                                               view->supports(present_mode::immediate)));
    controls->view = &*view;
    unsigned prior = 0;
    if (!startup(src, *gpu, *view, r, window, *controls,prior,ui.prefs)) {
        std::println("Intro playback failed");
        return 1;
    }
    if (controls->quit) {
        controls->view = nullptr;
        if (!gpu->wait(gpu->submitted()))
            return 1;
        return 0;
    }
    auto sound = std::make_unique<live::audio_session>();
    if (!sound->start(src,0,ui.prefs)) {
        std::println("Audio source initialization failed.");
        return 1;
    }
    auto connection=std::make_unique<live::connection>();
    auto checkpoint=std::make_unique<effect_history>(r);
    unsigned audio_tick{};
    std::uint64_t frozen{};
    double demo_ticks{};
    auto times = save::store{root}.execute({save::action::read_times});
    if (!times)
        std::println("Best times unavailable. Preserving unreadable file.");
    save::service files(save::store{root});
    bool dragging=false;
    auto host = sim::open_host();
    if (!host)
        return 1;
    auto session = sim::bind_stage(*host, *board);
    if (!session)
        return 1;
    auto w = std::as_const(*session).state().world;
    auto publish_world = [&] { session->edit_state([&](auto &state) noexcept { state.world = w; }); };
    // Best times stay outside the simulation. Each stage's ranks enter the rollback image when
    // that stage begins.
    save::best_times best{};
    if (times)
        best = times->times;
    auto enter_title = [&] {
        w.flow = sim::phase::title;
        w.unlocked = best.cleared;
        w.golf_award = best.golf_award;
        w.mods.bonus = sim::golf_balls(w.golf_award);
        w.result.records = best.stage(0);
        publish_world();
    };
    auto apply_volume = [&] {
        if (!ui.adjust_volume || !sound->controller.can_submit(2)) return true;
        if (!sound->volume(ui.prefs)) return false;
        ui.adjust_volume = false;
        return true;
    };
    bool assisted = false;
    live::input_gate gate{prior,prior};
    w.prior = prior;
    enter_title();
    auto prev = w;
    auto origin = std::uint64_t(hoshino::clock::qpc());
    auto frequency = std::uint64_t(hoshino::clock::qpc_frequency());
    auto ignore = [](const auto &) noexcept {};
    session->update(sunna::usec{0}, ignore);
    shell::display_controller display(*view,ui.prefs.vsync);
    std::uint64_t last_frame{}, last_cpu{},last_gpu{};
    ticket previous_frame{};
    auto previous_aa=ui.prefs.aa;
    float render_elapsed{};
    auto prepare_frame = [&](bool &render) -> bool {
        using enum live::change;
        bool reset=std::exchange(controls->reset_pacing,false);
        bool moved=std::exchange(controls->moved,false);
        auto confirmed=ui.prefs.display();
        if(reset || moved || settings.transition==apply)
            reset|=display.refresh(window,catalog,settings,confirmed,
                [&]{settings.dismiss_list();},[&](auto options){settings.cancel(options);});
        if(settings.transition==apply || settings.transition==revert) {
            if(!display.apply_pending(window,catalog,settings,confirmed,[&](unsigned width,unsigned height,auto options) {
                return r.resize(*gpu,width,height,view->status().pixels,options,ui.prefs.aa);
            })) return false;
            ui.prefs.apply(confirmed);
            controls->interrupt(hoshino::clock::qpc());
            reset=true;
        }
        unsigned cap=ui.prefs.framerate==save::limit::refresh?catalog.hz:unsigned(ui.prefs.framerate);
        render=display.prepare(*view,handles,catalog.hz,cap,tick_rate,ui.prefs.vsync,controls->minimized,
                               reset,previous_aa!=ui.prefs.aa,last_frame?origin+last_frame:0,last_cpu,last_gpu,[&] {
            last_gpu=previous_frame=0;
            previous_aa=ui.prefs.aa;
            render_elapsed=0;
            selector.reset_meter();
        });
        return true;
    };
    auto update_online = [&](std::uint64_t start, std::uint64_t elapsed, bool isolated) -> bool {
        frozen+=elapsed-last_frame;
        // Presentation (the local camera and personal overlays) applies to copies of the samples,
        // never to the worlds that polling and simulation advance.
        auto local_view=w;
        ui.room.decorate(local_view);
        auto p=live::sample(*controls,gate,ui,local_view,start,isolated);
        if(isolated && ui.room.browsing()) {
            controls->paste_invite=false;
            ui.room.clicked={};
        }
        auto &link=*connection;
        if(ui.room.screen!=live::lobby::playing) {
            // Co-op deviation: only advance the attract scene while solo time is frozen.
            // Drop excess catch-up after suspend, as for the offline burst limit.
            demo_ticks+=std::min(8.,double(elapsed-last_frame)*tick_rate/frequency);
            while(demo_ticks>=1) {r.advance(w);demo_ticks-=1;}
            link.lobby_input(p,ui,*controls,window,*board,files,best);
            if(ui.cue && !sound->local_cue(std::exchange(ui.cue,0u))) return false;
        } else if(link.net->state==online::status::failed) {
            ui.room.screen=live::lobby::off;
        } else {
            // Co-op deviation: only the host may change help for the next introduction.
            if(ui.room.owner && link.in_game) link.net->stage_help(ui.prefs.stage_help);
            local_view=w;
            ui.room.decorate(local_view);
            auto intent=link.in_game?link.gameplay(p,ui,local_view,files):input_packet{};
            // Co-op deviation: turn the local view even during a network
            // stall. Only the resulting world-space steering is submitted.
            if(link.queued.kind!=sim::action::none && link.net->decide(link.queued)) link.queued={};
            auto mode=live::bindings(local_view,ui);
            bool golfing=campaign::golf(local_view.goal.stage);
            bool golf_camera=golfing && local_view.flow==sim::phase::playing &&
                (mode==mojo::context::tee || mode==mojo::context::swing);
            bool golf_turn=golf_camera && local_view.golf.player==link.frame.slot;
            // Co-op deviation: either golfer may advance Stage Help and scorecards.
            bool golf_card=golfing && (local_view.flow==sim::phase::golf_card || local_view.flow==sim::phase::golf_finish ||
                (local_view.flow==sim::phase::playing && mode==mojo::context::dialogue && local_view.mods.elapsed));
            bool steering=link.in_game && !golfing && mode==mojo::context::play && link.followed==link.frame.slot;
            if((steering || golf_camera) && (golf_camera || live::can_capture(local_view,ui)))
                link.orbit.update(intent,float(elapsed-last_frame)*tick_rate/frequency);
            bool send_input=ui.room.overlay==sim::phase::playing && !ui.room.local_menu && (steering || golf_turn || golf_card);
            if(!send_input) link.retry_input={};
            else
                link.retry_input.accumulate(golfing?online::resolve_golf(intent,link.orbit.yaw,golf_turn||golf_card):
                                                          online::resolve(intent,link.orbit.yaw,true));
            if(link.retry_input!=link.sent) {
                if(link.net->submit(link.retry_input)) {
                    link.sent=link.retry_input.held_only();
                    link.retry_input={};
                }
            }
            // Co-op deviation: local selection audio must not wait for a network update.
            if(ui.cue && !sound->local_cue(std::exchange(ui.cue,0u))) return false;
            while(link.net->poll(link.frame)) {
                auto &f=link.frame;
                auto &a=f.confirmed;
                auto &cw=a.world;
                auto local=f.slot;
                if(cw.flow==sim::phase::title) {ui.room.screen=live::lobby::off;break;}
                bool fresh=link.generation!=a.generation;
                bool finished=cw.flow==sim::phase::game_complete && link.confirmed.flow!=cw.flow;
                bool golf_finished=campaign::golf(cw.goal.stage) && cw.flow==sim::phase::golf_finish &&
                    link.confirmed.flow!=cw.flow;
                // Co-op deviation: publish only confirmed host progress.
                // The Golf unlock shares a file with the untouched solo times.
                if(ui.room.owner && finished && times) {
                    best.cleared=1;
                    auto job=save::request{save::action::write_times};
                    job.times=best;saves.pending[saves.rankings]=job;
                }
                // Co-op deviation: each Golf client records only its own
                // completed score, not the winner's shared award tier.
                if(golf_finished && times && local<sim::players) {
                    auto tier=sim::golf_award_tier(cw.golf,local);
                    if(tier>best.golf_award) {
                        best.golf_award=tier;
                        auto job=save::request{save::action::write_times};
                        job.times=best;saves.pending[saves.rankings]=job;
                    }
                }
                if(ui.room.owner && fresh && link.in_game && cw.goal.stage!=link.confirmed.goal.stage && ui.prefs.autosave) {
                    ui.checkpoint(cw);
                    saves.pending[saves.checkpoint]=save::request{save::action::autosave,0,ui.progress};
                }
                auto end=link.present(f,prev,w,fresh);
                if(fresh || !link.orbit.initialized ||
                   (campaign::golf(w.goal.stage) && w.goal.stage!=link.orbit.stage)) link.orbit.enter(w,*board);
                link.orbit.track(prev,w,link.followed,fresh);
                // Co-op deviation: initialize spatial cues before either predicted or confirmed playback.
                {
                    if(fresh) sound->reset_field();
                    auto &field=sound->field;
                    field.focus=link.followed;field.visible=link.visible;
                    field.listener=w.position;field.yaw=link.orbit.yaw;field.headphones=ui.prefs.spatial_audio;
                    for(unsigned i=0;i<sim::players;++i) field.positions[i]=link.other[i].position;
                }
                link.in_game=true;
                link.generation=a.generation;
                auto &base=checkpoint->begin(r,fresh || cw.tick>link.tick+8);
                // Co-op deviation: predicted impacts bypass confirmed cue ordering.
                // Keep the delivery ledger outside rollback and retry dropped cues.
                auto impacts=[&](const online::pose &s,unsigned t) {
                    std::array<sim::point,sim::players> balls{};
                    for(unsigned i=0;i<sim::players;++i) balls[i]=s.balls[i].position;
                    return link.impacts.visit(s.generation,t,local,s.history[t%8],balls,
                        [&](unsigned cue,unsigned slot,sim::point origin)->rio::result<bool> {
                            return sound->impact(cue,{slot,origin});
                        },[&] {
#ifdef MOJO_GAMEPADS
                            if(ui.prefs.vibration && controls->focus && !controls->debug)
                                controls->pulse.store(160);
#endif
                        });
                };
                auto since=std::max(link.tick,cw.tick>8?cw.tick-8:0u);
                // Co-op deviation: rebuild missed ticks from cached poses
                // only inside the same generation and confirmation window.
                for(auto t=since+1;t<=cw.tick;++t) {
                    auto events=a.history[t%8];
                    if(!impacts(a,t)) return false;
                    for(auto &e:events) e.impact_sound=0;
                    auto &pose=link.recover(a,t);
                    for(unsigned i=0;i<sim::players;++i)
                        if(events[i].relocated || events[i].shatter) ++sound->sources.life[i];
                    base.advance_team(pose,local,*board,t,fresh && t==since+1);
#ifdef MOJO_GAMEPADS
                    if(t==cw.tick && !fresh)
                        controls->feedback(ui.prefs.vibration,link.confirmed,a.view(local),events[local]);
#endif
                    if(!sound->confirm(++audio_tick,events[local],0,
                                                false,nullptr,events,&pose,&*board)) return false;
                }
                checkpoint->present(r,end);
                for(unsigned k=1;k<=end;++k) {
                    auto &s=f.at(k);
                    link.poses[s.world.tick%link.poses.size()]=s;
                    if(!impacts(s,s.world.tick)) return false;
                    r.advance_team(s,local,*board,s.world.tick,false);
                }
                // Co-op deviation: discard obsolete private controls on transitions.
                if(fresh) {link.sent=link.retry_input={};link.queued={};}
                if(fresh || cw.flow!=link.confirmed.flow) {
                    ui.dismiss_online();
                }
                if((ui.room.overlay==sim::phase::ball_select || ui.room.overlay==sim::phase::infuser_select)
                   && (!a.alive(local) || w.respawn)) ui.room.overlay=sim::phase::playing;
                link.tick=cw.tick;
                link.confirmed=a.view(local);
                link.confirmed.flow=cw.flow;
            }
            if (!apply_volume()) return false;
        }
        if(!ui.room.online()) {
            bool failed=link.net && link.net->state==online::status::failed;
            sound->reset_field();
            link.close(ui,*controls);
            w=sim::start(*board);
            enter_title();
            prev=w;assisted=false;r.clear_effects();
            if(failed) ui.message("DISCONNECTED");
        }
        return true;
    };
    auto update_offline = [&](sunna::usec now, bool render, const debug::selection &choice, bool isolated) -> bool {
        bool edited = render && selector.apply(choice, w, *board, best.stage(campaign::golf(choice.stage) ? 0 : choice.stage));
        if (edited) {
            assisted = true;
            if (choice.jump || choice.auto_win) {
                if(ui.visible==live::page::options) ui.close_options();
                ui.visible = live::page::closed;
                controls->reset_edges = true;
                r.clear_effects();
            }
            prev = w;
        }
        bool skip = !ui.prefs.stage_help;
        if (w.skip_help != skip) {
            w.skip_help = skip;
            edited = true;
        }
        if (ui.load_stage) {
            ui.restore(w, *board, best);
            prev = w;
            edited = true;
            r.clear_effects();
            assisted = false;
        }
        if (edited) publish_world();
        auto input = [&](unsigned, sunna::tick tick, sunna::usec) noexcept {
            auto until = origin + frozen + std::uint64_t(tick) * frequency / tick_rate;
            return ui.filter(live::sample(*controls,gate,ui,w,until,isolated),w,files);
        };
        for (unsigned burst = 0; burst < 8; ++burst) {
            if(ui.room.online()) break;
            if (!session->update_with_inputs(now, ignore, input))
                break;
            if (controls->failed)
                return false;
            auto &state = std::as_const(*session).state();
            prev = w;
            w = state.world;
            auto events = state.events;
            if (w.tick != prev.tick)
                selector.consume(events);
            if (events.restarted && w.flow == sim::phase::title)
                assisted = false;
#ifdef MOJO_GAMEPADS
            controls->feedback(ui.prefs.vibration, prev, w, events);
#endif
            if (events.next_stage && ui.prefs.autosave && !assisted) {
                ui.checkpoint(w);
                saves.pending[saves.checkpoint] = save::request{save::action::autosave, 0, ui.progress};
                saves.publish(files);
            }
            bool finished = w.flow==sim::phase::game_complete && prev.flow!=w.flow;
            bool improved = w.golf_award>best.golf_award && w.flow==sim::phase::golf_finish;
            if ((events.ranked || finished || improved) && times && !assisted) {
                if (finished) best.cleared = 1;
                if (improved) best.golf_award=w.golf_award;
                if (events.ranked) best.stage(w.goal.stage) = w.result.records;
                save::request job{save::action::write_times};
                job.times = best;
                saves.pending[saves.rankings] = job;
                saves.publish(files);
            }
            if (!campaign::golf(w.goal.stage) && (events.next_stage || events.restarted) && w.result.records != best.stage(w.goal.stage)) {
                w.result.records = best.stage(w.goal.stage);
                publish_world();
            }
            bool reset = events.restarted || events.next_stage ||
                         (prev.flow == sim::phase::closing && w.flow == sim::phase::opening);
            r.advance_stage(w, events, *board, reset);
            if (reset || events.relocated)
                prev = w;
            if (!apply_volume()) return false;
            {
                if(reset) sound->reset_field();
                sound->field.listener=w.position;sound->field.focus=0;
                sound->field.headphones=ui.prefs.spatial_audio;sound->field.yaw=w.yaw;
            }
            if (!sound->confirm(++audio_tick, events, std::exchange(ui.cue, 0u),
                                          w.flow == sim::phase::title && ui.visible == live::page::options,
                                          sim::title_scene(w.flow)?&r.demo_events:nullptr,{},nullptr,&*board,sim::title_scene(w.flow)?nullptr:&w,
                                          &r.source->demo,&r.demo))
                return false;
            if (w.flow == sim::phase::advance || w.flow == sim::phase::quit) {
                // The step continues into every playable stage. The build exits when the stage
                // after the last playable one is requested.
                controls->quit = true;
                return true;
            }
        }
        return bool(session->status());
    };
    auto present_frame = [&](std::uint64_t start, const auto &extent, bool isolated, float lobby_dt,
                             float alpha, const sim::World &shown_prev, const sim::World &shown_world) -> bool {
        using enum live::change;
        // Retire old AA targets before opening a recorder. A surface rebuild can
        // still change the actual extent in acquire, checked again below.
        if(extent.width && extent.height && settings.transition==live::change::none &&
           !r.resize(*gpu,extent.width,extent.height,extent.pixels,ui.prefs.display(),ui.prefs.aa))
            ui.prefs.aa=save::antialias::off;
        auto cmd = gpu->record();
        if (!cmd)
            return false;
        auto target = view->acquire(*cmd);
        if (!target) {
            if(target.error().code==aria::error::lost || (settings.transition!=presenting && settings.transition!=confirm))
                return false;
            settings.cancel(ui.prefs.display());
            return true;
        }
        if (*target) {
            auto status = view->status();
            auto display=(settings.transition==presenting || settings.transition==confirm)?
                settings.pending:ui.prefs.display();
            if(!r.resize(*gpu,status.width,status.height,status.pixels,display,ui.prefs.aa)) {
                if(settings.transition==presenting || settings.transition==confirm) settings.cancel(ui.prefs.display());
                else if(ui.prefs.aa!=save::antialias::off) ui.prefs.aa={};
                else {ui.prefs.apply({});settings.transition=revert;}
                if(!r.resize(*gpu,status.width,status.height,status.pixels,ui.prefs.display())) return false;
            }
            if(ui.visible==live::page::options && extent.width==status.width && extent.height==status.height) {
                if(!isolated) live::begin_layout(controls->layout,shown_world,ui,status.width,status.height,1,1);
                mojo::ui::draw_options(selector,ui,status.width,status.height,lobby_dt,isolated?nullptr:&controls->layout);
            } else if(ui.show_lobby() && extent.width==status.width && extent.height==status.height) {
                if(!isolated) live::begin_layout(controls->layout,shown_world,ui,status.width,status.height,1,1);
                mojo::ui::draw_lobby(selector,ui,status.width,status.height,
                    lobby_dt,isolated?nullptr:&controls->layout);
            }
            // acquire() can rebuild the surface after the UI generated its pixel scissors.
            bool overlay = selector.visible() && extent.width == status.width && extent.height == status.height;
            const miyu::backdrop *glass = nullptr;
            if (overlay && !selector.panels.empty()) {
                // Keep Revert usable even when the optional glass allocation failed.
                if(auto made=r.panels.glass_backdrop(*gpu,r.width,r.height,r.pixels)) glass=*made;
            }
            if (!r.draw(*cmd, *target, s, *board, shown_prev, shown_world, alpha, ui, connection.get(),controls.get()) ||
                (overlay && !selector.record(*cmd, *target, glass, r.panels.widgets, r.panels.parameters(r.ui_slot))))
                return false;
        }
        auto shown = view->present(std::move(*cmd));
        last_cpu = std::uint64_t(hoshino::clock::qpc()) - start;
        if(!shown) return false;
        // Query the preceding frame before its slot is recycled, never wait for profiling.
        if(previous_frame && display.mailbox && ui.prefs.vsync)
            if(auto ns=gpu->gpu_nanoseconds(previous_frame))
                last_gpu=std::uint64_t(*ns*(double(frequency)/1e9)+.5);
        previous_frame=*shown;
        if(settings.presented(view->status().presents>extent.presents)) ui.option=0;
        return true;
    };
    auto frame = [&]() -> bool {
        bool render{};
        if (!prepare_frame(render)) return false;
        auto start = std::uint64_t(hoshino::clock::qpc());
        auto elapsed = start - origin;
        auto offline=elapsed-frozen;
        sunna::usec now{hoshino::clock::ticks_to_us(offline, frequency)};
        connection->reap();
        float dt=float(elapsed-last_frame)/frequency;
        settings.elapse(dt,controls->focus && !controls->minimized,ui.prefs.display());
        ui.pump(files,saves,dt);
        auto extent = view->status();
        selector.restricted=ui.room.online();
        bool was_debug=controls->debug;
        bool debug_down=render && (std::exchange(controls->clicked,false) || controls->mouse_down);
        render_elapsed+=dt;
        auto choice = render?selector.update(controls->debug, std::max(1u,extent.width), std::max(1u,extent.height),
            std::exchange(render_elapsed,0.f), controls->mouse_x, controls->mouse_y,
            was_debug && debug_down, w.goal.stage, w.result.bonus,
            w.mods.bonus, w.selected,
            saves.busy() || ui.visible == live::page::busy || ui.load_stage, !campaign::golf(w.goal.stage) && selector.eligible(w.flow), ui.prefs, &extent):debug::selection{w.result.bonus,w.goal.stage,w.mods.bonus,w.selected};
        bool isolated=was_debug || controls->debug || choice.jump || choice.auto_win;
        if(isolated || !controls->focus || controls->minimized) settings.dismiss_list();
        if(was_debug!=controls->debug) controls->interrupt(start);
        // Co-op deviation: the encrypted session owns gameplay. Never feed a
        // predictor back to the offline session or publish a guest checkpoint.
        if (ui.room.online()) {
            if (!update_online(start,elapsed,isolated)) return false;
        } else {
            if (!update_offline(now,render,choice,isolated)) return false;
            if (controls->quit) return true;
        }
        controls->enable_debug(!ui.room.online());
        last_frame=elapsed;
        if (!sound->select(src, sim::title_scene(w.flow) ? 0 : campaign::world(w.goal.stage)))
            return false;
        auto alpha = connection->in_game ?
            connection->sample(sunna::now(),prev,w) : ui.room.browsing()?float(demo_ticks):session->alpha(now);
        bool capture=controls->focus && !controls->minimized && !isolated && live::can_capture(w,ui) &&
            (!connection->in_game || (ui.room.overlay==sim::phase::playing && connection->followed==connection->frame.slot));
        bool drag=controls->focus && !isolated && !capture && controls->layout.drag.has_value();
        if(dragging!=drag) {
            dragging=drag;window.cursor(!capture,capture,drag);
        }
#ifdef MOJO_GAMEPADS
        if(!ui.prefs.vibration) controls->pulse.store(1);
#endif
        if(capture!=controls->captured) {
            controls->captured=capture;
            window.cursor(!capture,capture);
            controls->interrupt(start);
        }
        auto shown_prev=prev, shown_world=w;
        if(connection->in_game) {
            connection->orbit.display(shown_prev,*board,true);
            connection->orbit.display(shown_world,*board);
            ui.room.decorate(shown_world);
        } else if(capture) {
            // PC deviation: preview unconsumed counts without advancing solo play.
            auto consumed=controls->last_tick;
            if(prev.tick==w.tick || prev.flow!=w.flow) consumed={};
            live::display_camera(shown_prev,shown_world,consumed,controls->pending(start,ui.prefs));
        }
        // Co-op deviation: the audible listener shares the corrected display interval.
        {
            sound->routes.select(ui.prefs.endpoint);
            if(sound->routes.snapshots.available()) {
                rio::wasapi::endpoints list;
                if(sound->routes.read(list) && settings.devices(list))
                    if(auto labels=r.panels.prepare_labels(*gpu,settings.outputs)) settings.label_image=*labels;
            }
            if(connection->in_game) {
                using namespace sim;
                auto &field=sound->field;
                field.listener=prev.position+(w.position-prev.position)*alpha;
                field.headphones=ui.prefs.spatial_audio;
                for(unsigned i=0;i<players;++i) if(field.visible&(1u<<i)) {
                    auto start=connection->previous[i].position;
                    field.positions[i]=start+(connection->other[i].position-start)*alpha;
                }
            }
            sound->field.yaw=shown_prev.yaw+stage::shortest_arc(shown_world.yaw-shown_prev.yaw)*alpha;
            sound->update_sources();
        }
        if(!render) return true;
        return present_frame(start,extent,isolated,dt,alpha,shown_prev,shown_world);
    };
    auto advance = [&]() noexcept {
        if (!controls->quit && !controls->failed && !frame())
            controls->failed = true;
    };
    while (!controls->quit && !controls->failed) {
        window.pump(advance);
        advance();
    }
    controls->view = nullptr;
    sound.reset();
    if(ui.visible==live::page::options) ui.close_options();
    while (ui.publish_options || saves.busy() || ui.deferred || ui.detached || ui.discard_reply || ui.visible==live::page::busy) {
        connection->reap();
        ui.pump(files,saves);
        std::this_thread::yield();
    }
    if (ui.background_error)
        std::println("Campaign checkpoint or best times could not be saved");
    if (!gpu->wait(gpu->submitted()))
        return 1;
    if (controls->failed) {
        std::println("Live run failed at tick {}", w.tick);
        return 1;
    }
    return 0;
}
}
