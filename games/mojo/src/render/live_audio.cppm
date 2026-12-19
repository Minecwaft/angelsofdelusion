export module mojo.live:audio;
import std;
import hoshino;
import nangong;
#ifdef MOJO_GAMEPADS
import nangong.gameinput;
#endif
import rio;
import rio.windows;
import mojo.audio;
import mojo.pack;
import mojo.save;
import mojo.checkpoint;
import mojo.audio_assets;
import mojo.assets;
import mojo.input;
import shell;
import mojo.coop;
import mojo.stage;
import mojo.online;
import sunna;
import norma;
import aria;

export namespace mojo::live {
// Menu requests share a single worker with automatic writes. Each pending
// write is a complete snapshot, so a newer one of the same kind supersedes it.
struct background_saves : shell::save_queue<save::request, 3> {
    enum slot { checkpoint, rankings, preferences };
    std::optional<save::preferences> writing;
    save::preferences saved{};
    void publish(auto &files) noexcept {
        save_queue::publish(files, [this](const save::request &job) {
            if (job.op==save::action::settings) writing=job.options;
        });
    }
};

// Co-op deviation: listen from the followed marble. Fixed cues keep their disc origins,
// while moving cues follow one emitter life.
using emitter = rio::emitter<sim::point, sim::players>;
using sound_field = rio::sound_field<sim::point, sim::players>;
struct audio_session : shell::audio_host {
    audio::effects effects;
    audio::tracks music;
    audio_session() : audio_host({.master=.2f}) {}
    // Quiesce voices before their title-owned banks go out of scope.
    ~audio_session() { stop_output(); }
    // Co-op deviation: positioned cues follow their marbles (rio::source_tracker).
    rio::source_tracker<sim::point, sim::players> sources;
    sound_field &field = sources.field;
    rio::result<bool> remember(rio::result<rio::u64> sent,emitter src,rio::spatial_target target,
                               unsigned id,rio::u64 at) noexcept {
        auto &s=effects.sounds[id-audio::effects::first];
        auto length=(rio::u64(s.pcm().size()/s.channels)*rio::unity+s.step-1)/s.step;
        sources.track(sent,src,target,at+length+112);
        return submitted(sent);
    }
    void reset_field() noexcept { sources.reset(); }
    void update_sources() noexcept {
        poll();
        sources.update(controller);
    }
    unsigned track{}, preparing{};
    rio::u64 track_sequence{};
    rio::voice_handle track_voice{};
    bool muted{};
    std::array<rio::u64,sim::players> infuser_until_frame{};
    // Co-op deviation: predicted impacts use the next available mix sample.
    // Advancing the confirmed timeline here would discard older pickups.
    rio::result<bool> impact(unsigned id,emitter src) noexcept {
        if(!effects.contains(id)) return rio::fail(rio::error::missing);
        auto &s=effects.sounds[id-audio::effects::first];
        auto at=controller.earliest();
        auto target=field.locate(src);
        return remember(controller.play({s.clip,{1,1},s.step,128,rio::bus::effects,0,target},at),src,target,id,at);
    }
    static bool transient(rio::failure failure) noexcept {
        return failure.code == rio::error::busy || failure.code == rio::error::full;
    }
    // Zero is the timeline's duplicate-event sentinel. A dropped or duplicate
    // cue is nonfatal but must not reserve the infuser channel.
    static rio::result<bool> submitted(rio::result<rio::u64> sent) noexcept {
        if (sent) return *sent != 0;
        if (transient(sent.error())) return false;
        return std::unexpected(sent.error());
    }
    // Co-op deviation: preview settings and navigation at the next mix
    // sample without advancing the confirmed gameplay event clock.
    rio::result<bool> local_cue(unsigned id) noexcept {
        if(!effects.contains(id)) return rio::fail(rio::error::missing);
        poll();
        auto &s=effects.sounds[id-audio::effects::first];
        float gain=id==cue::music_preview?.5f:1.f;
        auto group=id==cue::music_preview?rio::bus::music:rio::bus::effects;
        return submitted(controller.play({s.clip,{gain,gain},s.step,128,group},controller.earliest()));
    }
    rio::result<void> select(const pack::assets_view &source, unsigned world) {
        // The title and stage streams use musicRSIDs (28c190).
        if (world > campaign::golf_world)
            return rio::fail(rio::error::argument,0,"music world");
        unsigned next = sound::music[world];
        music.collect(controller);
        if (preparing && preparing != next) {
            music.discard();
            preparing = 0;
        }
        if (track == next) return {};
        if (!preparing) {
            auto queued = music.prepare(controller, audio::music_job{source.music(world)}, true);
            if (!queued) {
                if (transient(queued.error())) return {};
                return std::unexpected(queued.error());
            }
            preparing = next;
        }
        if (!music.ready()) return {};
        auto playing = music.commit(controller);
        if (!playing) {
            // A full mixer queue leaves the primed slot unpublished. Retry it
            // on the next frame without reopening the stream.
            if (transient(playing.error()) && music.ready()) return {};
            music.discard();
            preparing = 0;
            if (transient(playing.error())) return {};
            return std::unexpected(playing.error());
        }
        preparing = 0;
        track_sequence = *playing;
        track_voice = {};
        muted = false;
        track = next;
        return {};
    }
    using start_error=std::variant<norma::failure,rio::failure>;
    hoshino::result<void,start_error> start(const pack::assets_view &source,unsigned world,const save::preferences &prefs) {
        for(unsigned i=0;i<effects.sounds.size();++i) {
            auto &s=effects.sounds[i];
            auto &clip=source.data.sounds[i];
            s.mapped=clip.pcm.slice(source.data.samples);
            s.channels=clip.channels;
            s.step=clip.step;
        }
        effects.bind(controller, 0)??;
        select(source, world)??;
        volume(prefs,0)??;
        launch(prefs);
        return {};
    }
    rio::result<void> intro(std::span<const std::int16_t> samples,unsigned rate,const save::preferences &prefs) {
        auto bank = controller.begin_bank()??;
        auto step = unsigned(std::uint64_t(rate) * rio::unity / rio::rate);
        auto clip = controller.attach(bank, {samples, {}, nullptr, 2, 0, 0, step})??;
        controller.play({clip, {1, 1}, step, 255}, controller.earliest())??;
        controller.volume(0,prefs.effects*.1f,controller.earliest())??;
        launch(prefs);
        return {};
    }
    void launch(const save::preferences &prefs) {
        field.headphones=prefs.spatial_audio;
        routes.select(prefs.endpoint);
        effects.events.reset(effects.bank.generation,controller.earliest());
        start_output();
    }
    rio::result<void> volume(const save::preferences &p,unsigned ramp=128) {
        auto at=controller.earliest();
        controller.volume(0,p.effects*.1f,at,ramp)??;
        controller.volume(1,p.music*.2f,at,ramp)??;
        return {};
    }
    void poll() noexcept {
        rio::reply r{};
        while (controller.poll(r)) {
            sources.on_reply(r);
            if (!r.accepted) {
                if (r.sequence == track_sequence) track = 0;
                continue;
            }
            if (r.sequence == track_sequence)
                track_voice = r.voice;
        }
    }
    // Title replay keeps the stage cues from BreakBlockActor, HandleBallCollisionResponse, MoveBallActor
    // and DisposeBlockActor. Only force feedback is suppressed.
    bool confirm(unsigned tick, const sim::TickEvents &e, unsigned preview, bool mute_title,
                 const sim::TickEvents *replay = nullptr,
                 std::span<const sim::TickEvents> team = {}, const online::pose *pose=nullptr,const sim::board *board=nullptr,const sim::World *local=nullptr,
                 const sim::board *replay_board=nullptr,const sim::World *replay_world=nullptr) {
        poll();
        if (track_voice.generation && muted != mute_title) {
            float level = mute_title ? 0.f : .5f;
            auto changed = controller.change(track_voice, rio::action::gain, controller.earliest(), 128, {level, level});
            if (changed) muted = mute_title;
            else if (!transient(changed.error())) return false;
        }
        if (music.failed() || output.state.load()==rio::device_state::faulted)
            return false;
        auto at = controller.earliest(), offset = rio::u64(tick) * 800;
        if (at > offset + effects.events.origin)
            effects.events.origin = at - offset;
        unsigned sequence = 0;
        auto submit_cue = [&](unsigned id,emitter src={}) -> rio::result<bool> {
            if (!effects.contains(id))
                return rio::fail(rio::error::missing);
            audio::audio_event event{tick, sequence++, id, effects.bank.generation, {1, 1}, effects.sounds[id-audio::effects::first].step};
            if (id == cue::music_preview) {
                event.group = rio::bus::music;
                event.gain = {.5f, .5f};
            }
            auto spatial=field.locate(src);
            return remember(effects.confirm(controller,event,tick,spatial),src,spatial,id,effects.events.origin+offset);
        };
        auto cue = [&](unsigned id,emitter src={}) { return submit_cue(id,src).has_value(); };
        if (preview && !cue(preview))
            return false;
        auto play = [&](const sim::TickEvents &e,unsigned slot=0,const sim::board *source=nullptr,const sim::World *replayed=nullptr) {
            // Co-op deviation: the same disc cue can represent a pickup or turbo.
            // Shared unlocks, rewards and UI keep their original stereo recording.
            emitter fixed{},moving{};
            if(pose) {
                auto pos=pose->balls[slot].position;
                fixed={slot,pos};
                moving={slot,pos,true};
            }
            auto *world=replayed?replayed:pose?&pose->world:local;
            auto *events_board=source?source:board;
            auto remaining=e.destroyed;
            auto action=[&](unsigned id,unsigned index) {
                if(id==cue::key_get || id==cue::lock_open || (id>=cue::ball_one && id<=cue::upgrade)) return cue(id);
                if(e.moving_actions&(1u<<index)) return cue(id,moving);
                // Co-op deviation: match one-shot pickups to their destroyed elements.
                // Random hazards and mobile enemies use the marble at interaction time.
                if(world && events_board) {
                    auto &elements=sim::level(*events_board,*world).layout.elements;
                    auto found=elements.size();
                    remaining.for_each([&](unsigned k) noexcept {
                        if(found!=elements.size() || k>=elements.size()) return;
                        auto &el=elements[k];
                        if(!sim::is_block_kind(el.kind) && !stage::enemy_kind(el.kind) &&
                           stage::traits_of(el.kind_enum()).cue==id) found=k;
                    });
                    if(found<elements.size()) {
                        remaining.clear(unsigned(found));
                        return cue(id,{slot,elements[found].center,false,true});
                    }
                }
                return cue(id,fixed);
            };
            if (e.action_sound && !action(e.action_sound,0))
                return false;
            for (unsigned i = 0; i < e.queued_count; ++i)
                if (!action(e.queued[i],i+1))
                    return false;
            if (e.brake_sound && !cue(cue::brake,moving))
                return false;
            // Catch-up ticks can share controller.earliest(). Gate the star channel in sample time.
            auto scheduled = effects.events.origin + offset;
            if (e.infuser_sound && scheduled >= infuser_until_frame[slot]) {
                let case {.value: auto sent} = submit_cue(e.infuser_sound,moving) else { return false; };
                if (sent) {
                    auto &r = effects.sounds[e.infuser_sound-audio::effects::first];
                    auto frames = r.channels ? r.pcm().size() / r.channels : 0;
                    infuser_until_frame[slot] = scheduled + (rio::u64(frames) * rio::unity + r.step - 1) / r.step;
                }
            }
            if (e.sound && !cue(e.sound,(e.fell || e.portal_sound)?fixed:emitter{}))
                return false;
            if (e.target_sound && !cue(cue::target_missed))
                return false;
            // HandleCollisions plays each broken block's BreakBlockActor cue.
            for (unsigned c = 0; c < sim::colors; ++c) {
                if(world && events_board) {
                    auto &layout=sim::level(*events_board,*world).layout;
                    bool ok=true;
                    e.destroyed.for_each([&](unsigned k) noexcept {
                        if(ok && sim::breaks_block(layout,k,c))
                            ok=cue(sim::break_cue[c],{slot,layout.elements[k].center,false,true});
                    });
                    if(!ok) return false;
                }
            }
            if (e.impact_sound && !cue(e.impact_sound))
                return false;
            // DisposeBlockActor plays 3515 for the last colored block and 3516 for the last block.
            return (!e.final_blocks || cue(cue::final_blocks)) && (!e.cleared || cue(cue::clear));
        };
        // Co-op deviation: keep separate cue queues and infuser cooldowns.
        // Board-wide clear and target events are emitted by slot zero only.
        if(!team.empty()) {
            for(unsigned i=0;i<team.size();++i)
                if(!play(team[i],i)) return false;
            return true;
        }
        return play(e) && (!replay || play(*replay,0,replay_board,replay_world));
    }
};

using shell::presentation_mode;

}
