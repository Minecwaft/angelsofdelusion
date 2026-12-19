export module shell;
import std;
import hoshino;
import aria;
import miyu;
import rio;
import rio.windows;
import nangong;

export namespace shell {
// Slots are in priority order. An occupied slot holds the newest complete
// request of its kind until the service accepts it.
template<class Request, unsigned N> struct save_queue {
    std::array<std::optional<Request>, N> pending{};
    bool publishing{};
    bool busy() const noexcept {
        return publishing || std::ranges::any_of(pending, [](const auto &r) { return r.has_value(); });
    }
    void publish(auto &files, auto accepted) noexcept {
        if (publishing) return;
        for (auto &job : pending) {
            if (!job) continue;
            if (files.submit(*job)) {
                accepted(*job);
                publishing = true;
                job.reset();
            }
            return;
        }
    }
};

class audio_host {
    std::jthread worker;
    bool stopped{};
public:
    rio::controller controller;
    rio::mixer mixer;
    rio::output_device output{mixer};
    rio::wasapi::routing routes;

    explicit audio_host(rio::mixer_config mix = {}) : mixer(controller, mix) {}
    void start_output() {
        worker=std::jthread([this] {
            output.status=rio::wasapi::recover(output,routes);
            output.state.store(output.status?rio::device_state::closed:rio::device_state::faulted);
        });
    }
    void stop_output() noexcept {
        if (std::exchange(stopped, true)) return;
        output.shutdown.request_stop();
        if (worker.joinable()) worker.join();
        mixer.quiesce();
    }
    ~audio_host() { stop_output(); }
};

class fps_meter {
    char fps_text[16]{},ms_text[32]{};
    // Average up to 120 accepted frames, refreshing the display four times a second.
    std::array<float, 120> times{};
    std::uint64_t last_presents{}, last_out_of_date{};
    std::optional<aria::present_mode> last_mode;
    bool last_vsync{};
    unsigned time_head{}, time_count{};
    float shown_fps{}, shown_ms{}, since_refresh{};

public:
    bool cached() const noexcept { return since_refresh > 0; }
    float frame_rate() const noexcept { return shown_fps; }
    void meter(miyu::draw_list &draw, unsigned width,unsigned height,float alpha) noexcept {
        if(!width || !height) return;
        float s=std::clamp(height/1080.f,.75f,2.f);
        float left=std::round(width-144*s),top=std::round(height-88*s);
        miyu::canvas paint{draw,float(width),float(height),left,top,s};
        if(shown_fps && (!since_refresh || !fps_text[0])) {
            hoshino::text_buffer fps(fps_text,sizeof fps_text-1),ms(ms_text,sizeof ms_text-1);
            *fps.put(unsigned(shown_fps+.5f)).end()=0;
            *ms.put(shown_ms,2).put(" ms").end()=0;
        }
        unsigned first=unsigned(draw.storage->indices.size());
        paint.fill(0,0,128,72,14,0x101116,.74f*alpha);
        paint.label(fps_text[0]?fps_text:"-",75,23,28,0xfffaf2,alpha,1,true);
        paint.label("FPS",83,24,15,0xffbf58,alpha,-1,true);
        paint.label(ms_text[0]?ms_text:"- ms",64,51,17,0xfffaf2,alpha);
        draw.commands.push_back({0,0,width,height,first,unsigned(draw.storage->indices.size())-first});
    }
    void reset_meter() noexcept {
        fps_text[0]=ms_text[0]=0;
        time_count=time_head=0;shown_fps=shown_ms=since_refresh=0;
        last_mode.reset();
    }
    void sample(float dt, const aria::surface_status *surface, bool vsync) noexcept {
        // Live dt spans the previous iteration. A minimized window submits
        // without presenting, and a stale swapchain can reject a present.
        if (surface) {
            bool accepted = surface->presents == last_presents + 1 &&
                            surface->out_of_date == last_out_of_date && surface->mode == last_mode && vsync == last_vsync;
            last_vsync = vsync;
            last_presents = surface->presents;
            last_out_of_date = surface->out_of_date;
            last_mode = surface->mode;
            if (!accepted) {
                reset_meter();
                last_mode=surface->mode;
                return;
            }
        }
        times[time_head] = dt;
        time_head = (time_head + 1) % times.size();
        time_count = std::min<unsigned>(time_count + 1, times.size());
        since_refresh += dt;
        if (since_refresh < .25f)
            return;
        since_refresh = 0;
        float sum = 0;
        unsigned n = time_count;
        for (unsigned i = 0; i < n; ++i) {
            float v = times[(time_head + times.size() - 1 - i) % times.size()];
            sum += v;
        }
        shown_ms = n ? sum / float(n) * 1000 : 0;
        shown_fps = sum > 0 ? float(n) / sum : 0;
    }

};

inline aria::present_mode presentation_mode(bool vsync, bool mailbox, bool paced, bool immediate = true) noexcept {
    using aria::present_mode::fifo;
    if (vsync) return mailbox && paced ? aria::present_mode::mailbox : fifo;
    if (immediate) return aria::present_mode::immediate;
    return mailbox ? aria::present_mode::mailbox : fifo;
}

class display_controller {
    hoshino::clock::frame_pacer pacer;
    aria::present_mode requested;
    bool previous_vsync;
    unsigned phase{}, previous_limit{};
public:
    bool mailbox;
    display_controller(aria::surface &surface, bool vsync)
        : requested(surface.status().mode), previous_vsync(vsync),
          mailbox(surface.supports(aria::present_mode::mailbox)) {}

    // The title owns the saved options and may dismiss a menu on a monitor change.
    template<class Options>
    static bool refresh(nangong::window &window,nangong::display_catalog<Options> &catalog,
                        nangong::display_confirm<Options> &state,Options confirmed,
                        auto dismiss,auto cancel) {
        using enum nangong::display_change;
        auto current=window.monitor();
        if(!current) return false;
        const auto old=catalog.monitor;
        catalog.refresh(*current);
        if(old.work_width!=current->work_width || old.work_height!=current->work_height ||
           old.frame!=current->frame) {
            dismiss();
            if(!catalog.supports(state.pending)) cancel(confirmed);
        }
        const bool invalid=!catalog.supports(confirmed);
        if(old.desktop==current->desktop && !invalid &&
           (state.transition==none || catalog.supports(state.pending))) return false;
        cancel(confirmed);
        // Moving a valid fixed window should not recenter it under the pointer.
        if(invalid || !unsigned(confirmed.mode)) state.transition=revert;
        return true;
    }

    template<class Options>
    static bool place(nangong::window &window,const nangong::display_catalog<Options> &catalog,
                      Options &confirmed) {
        if(catalog.place(window,confirmed)) return true;
        confirmed={};
        return catalog.place(window,confirmed);
    }

    template<class Options>
    static bool apply_pending(nangong::window &window,const nangong::display_catalog<Options> &catalog,
                              nangong::display_confirm<Options> &state,Options &confirmed,auto resize) {
        using enum nangong::display_change;
        const auto pending=state.pending;
        const bool framed=unsigned(pending.mode)!=0;
        const auto &d=catalog.monitor.desktop;
        if(state.transition==apply && catalog.supports(pending) &&
           resize(framed?pending.width:unsigned(d.width),framed?pending.height:unsigned(d.height),pending) &&
           catalog.place(window,pending)) {
            state.transition=presenting;
            state.seconds=state.keep_seconds;
        } else {
            if(!place(window,catalog,confirmed)) return false;
            state.pending=confirmed;
            state.transition=none;
        }
        ++state.revision;
        return true;
    }

    bool prepare(aria::surface &surface, hoshino::surface_handles handles,
                 unsigned hz, unsigned cap, unsigned service_hz, bool vsync, bool minimized,
                 bool reset, bool targets_changed, std::uint64_t anchor,
                 std::uint64_t cpu, std::uint64_t gpu, auto restart) {
        // Service input and simulation even on frames skipped for a low display cap.
        const unsigned divisor = cap && cap < service_hz ? (service_hz - 1 + cap) / cap : 1;
        if (reset || vsync != previous_vsync || cap != previous_limit || targets_changed) {
            restart();
            gpu = 0;
            mailbox = surface.supports(aria::present_mode::mailbox);
            pacer.reset(anchor, cap * divisor);
            phase = anchor ? 1 % divisor : 0;
            previous_vsync = vsync;
            previous_limit = cap;
        }
        const bool render = !minimized && !phase;
        phase = (phase + 1) % divisor;
        if (minimized || (cap && (!vsync || cap < hz)))
            pacer.limit(minimized ? service_hz : cap * divisor);
        if (render) {
            const bool paced = vsync && mailbox && ((cap && cap < hz) || pacer.pace(handles, cpu, gpu));
            auto mode = presentation_mode(vsync, mailbox, paced, surface.supports(aria::present_mode::immediate));
            if (mode != requested || reset) {
                surface.set_mode(mode);
                requested = mode;
            }
        }
        return render;
    }
};
}
