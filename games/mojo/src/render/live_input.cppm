export module mojo.live:input;
import std;
import hoshino;
import nangong;
#ifdef MOJO_GAMEPADS
import nangong.gameinput;
#endif
import rio;
import rio.windows;
import mojo.audio;
import mojo.save;
import mojo.checkpoint;
import mojo.audio_assets;
import mojo.assets;
import mojo.input;
import miyu;
import mojo.coop;
import mojo.stage;
import mojo.online;
import sunna;
import norma;
import aria;
import :audio;

export namespace mojo::pc {
// The PS2's 640 by 448 canvas is the logical space for every menu's hit regions.
using target = miyu::target<command>;
using interface = miyu::pointer_map<command, 640, 448, 48>;
}

export namespace mojo::live {
struct input {
    // Co-op deviation: Ctrl+V is an action. Never accumulate typed secrets.
    bool allow_paste{},paste_invite{},paste_held{};
    struct key {
        std::uint64_t time;
        unsigned usage;
        bool down;
    };
    std::array<key, 2048> queue{};
    pc::keyboard held{};
    unsigned head{}, tail{};
    aria::surface *view{};
    bool minimized{}, reset_pacing{},moved{};
    // Co-op deviation: ignore Insert before it can interrupt online controls.
    // Latch held keys through disconnect so auto-repeat cannot open Debug.
    bool allow_debug{true};
    void enable_debug(bool enabled) noexcept {
        allow_debug = enabled;
        if (!enabled && debug) {
            debug = clicked = false;
            layout.cancel_press();
        }
    }
    bool quit{}, failed{}, focus = true, reset_edges{}, debug{}, insert_down{}, mouse_down{}, clicked{};
    int mouse_x{}, mouse_y{};
    // Raw capture is independent of optional GameInput. The window pump
    // supplies absolute client coordinates for the last presented layout.
    nangong::input<> raw{0};
    pc::interface layout{};
    context mode{context::movie};
    input_packet last_tick{};
    pc::keyboard blocked_keys{};
    unsigned screen{},buttons{},suppressed{};
    std::array<bool,2> recenter{},deflected{};
    int scrolling{},last_x{},last_y{};
    bool gamepad{},captured{},charging{},reset_charge{},right_down{};
    std::uint64_t ignore_through{};
    void interrupt(std::uint64_t time) noexcept {
        ignore_through=time;
        paste_invite=false;
        layout.cancel_press();
        reset_charge|=charging;charging=right_down=false;
        buttons=0;scrolling=0;
        blocked_keys=held;
        reset_edges=true;
    }
    void pointer_owner(bool pad) noexcept {
        gamepad=pad;
        layout.cancel_press();
        if(charging) {charging=false;reset_charge=true;}
    }
    input_packet pending(std::uint64_t until,const save::preferences &prefs) noexcept {
        input_packet p{};
        auto &q=raw.gameplay;
        auto b=q.inspect(until,false);
        if(b) for(;;) {
            auto next=q.peek(*b);
            if(!next || !*next) break;
            auto &e=**next;
            if(e.time>ignore_through && e.type==nangong::input_kind::mouse && !(e.flags&1))
                pc::motion(p,e.x,e.y,e.code&0x400?e.low:0,prefs.sensitivity,prefs.mouse_y);
            q.advance(*b);
        }
        return p;
    }
#ifdef MOJO_GAMEPADS
    nangong::gamepads<> pads;
    nangong::state state;
    std::atomic<bool> attached{};
    // Device lifecycle comes from GameInput. Only the output worker calls play().
    struct device_event {
        std::uint64_t token;
        nangong::pads::output_id id;
        nangong::pads::event type;
    };
    hoshino::spsc<device_event, 64> devices;
    std::atomic<unsigned> pulse{};
    std::jthread output;
    void feedback(bool enabled, const sim::World &before, const sim::World &after, sim::TickEvents e) noexcept {
        if (!enabled || !focus || debug || e.restarted || e.next_stage) {
            pulse.store(1);
            return;
        }
        // DrawBallColorChangeAnimation 253040. Map the two PS2 motors to GameInput low/high.
        if (e.fell || e.relocated)
            pulse.store(256 + 230);
        else if (after.color_phase != before.color_phase)
            pulse.store(after.color_phase == 1 ? 155 : after.color_phase == 2 ? 180 : 256 + 150);
    }
    void run_output(std::stop_token stop) noexcept {
        using namespace std::chrono;
        device_event pad{};
        bool active = false;
        steady_clock::time_point end{};
        auto silence = [&] {
            if (active)
                (void)pads.play(pad.id, {});
            active = false;
        };
        while (!stop.stop_requested()) {
            device_event change{};
            while (devices.pop(change)) {
                pulse.store(1);
                if (change.type == nangong::pads::event::connected) {
                    silence();
                    pad = change;
                } else if (change.token == pad.token) {
                    silence();
                    pad = {};
                }
            }
            auto value = pulse.exchange(0);
            if (value == 1 || (active && steady_clock::now() >= end))
                silence();
            if (pad.token && value > 1) {
                float level = float(value & 255) / 255.f;
                nangong::pads::rumble motors{};
                (value >= 256 ? motors.high : motors.low) = level;
                if (pads.play(pad.id, motors)) {
                    active = true;
                    end = steady_clock::now() + milliseconds(100);
                }
            }
            std::this_thread::sleep_for(milliseconds(5));
        }
        silence();
    }
    void on_device(std::uint64_t token, nangong::pads::output_id id, nangong::pads::event type) noexcept {
        if (!devices.push_one({token, id, type})) pulse.store(1);
    }
    explicit input(bool enable=true) {
        if(!enable) return;
        pads.output.emplace(std::constant_wrapper<&input::on_device>{}, *this);
        // GameInput can block on initial enumeration. Keep device arrivals
        // ordered before readings without holding up the window or keyboard.
        output = std::jthread([this](std::stop_token stop) {
            if(stop.stop_requested() || !pads.start()) return;
            attached.store(true,std::memory_order_release);
            run_output(stop);
        });
    }
    ~input() {
        if (output.joinable()) {
            output.request_stop();
            output.join();
        }
        pads.shutdown();
    }
#else
    explicit input(bool=true) {}
#endif
    void receive(this input &self, const nangong::report &report) noexcept {
        using nangong::kind;
        match (report.type) {
            case kind::close => { self.quit = true; }
            case kind::resize => {
                bool minimized = report.x <= 0 || report.y <= 0;
                if (minimized != self.minimized) self.reset_pacing = true;
                self.minimized = minimized;
                if(minimized) {
                    self.interrupt(report.time);
                    self.captured=self.mouse_down=self.clicked=false;
                }
                if (self.view) self.view->resized();
            }
            case kind::dpi or kind::move => {self.moved=true;self.layout.cancel_press();}
            case kind::display => { self.reset_pacing = true; }
            case kind::focus => {
                self.focus = report.x != 0;
                if(self.focus) self.ignore_through=report.time;
                if (!self.focus) {
                    // Focus loss clears held input without accepting a release-driven dialog.
                    self.captured=self.insert_down=self.mouse_down=self.clicked=self.paste_held=false;
                    self.reset_edges = true;
                    self.interrupt(report.time);
                    self.raw.release_held();
                    self.held.clear();
                    self.blocked_keys.clear();
                    self.head = self.tail;
#ifdef MOJO_GAMEPADS
                    self.pulse.store(1);
                    self.pads.release_held();
                    self.state = {};
#endif
                }
            }
            case kind::text => {
                // WM_CHAR repeats while V is held, including across a cancelled join.
                if(report.x==22 && !std::exchange(self.paste_held,true) && self.allow_paste &&
                   self.focus && !self.debug && !self.minimized) self.paste_invite=true;
            }
            case kind::pointer => {
                if (!self.focus) return;
                if(!self.debug && !self.minimized && !self.captured &&
                   (report.code || std::abs(report.x-self.last_x)+std::abs(report.y-self.last_y)>2)) {
                    self.last_x=report.x;self.last_y=report.y;
                    self.gamepad=false;
                    self.layout.pointer(report.x,report.y,report.code,report.time,hoshino::clock::qpc_frequency());
                }
                self.mouse_x = report.x;
                self.mouse_y = report.y;
                if (report.code == 1)
                    self.clicked = self.mouse_down = true;
                if (report.code == 2)
                    self.mouse_down = false;
            }
            case kind::key => {
                if (!self.focus || self.minimized) return;
                if(report.usage=='V' && !report.x) self.paste_held=false;
                if (report.usage == 0x2d) {
                    if (self.allow_debug && report.x && !self.insert_down) {
                        self.debug = !self.debug;
                        self.interrupt(report.time);
                        self.clicked = false;
                        self.reset_edges = true;
                    }
                    self.insert_down = report.x != 0;
                    return;
                }
                if (report.usage < 256) {
                    if (self.tail - self.head == self.queue.size()) {
                        self.failed = true;
                        return;
                    }
                    self.queue[self.tail++ % self.queue.size()] = {report.time, report.usage, report.x != 0};
                }
            }
            case kind::mouse or kind::button or kind::axis or kind::hat or kind::arrival or kind::removal or
                 kind::composition => {}
        }
    }
    input_packet collect(std::uint64_t until, unsigned prior,const save::preferences &prefs={}) noexcept {
        const auto active_keys=held & ~blocked_keys;
        const unsigned keyboard=merge({},active_keys,0,mode).held;
        input_packet pad{};
        unsigned pressed = 0, released = 0;
#ifdef MOJO_GAMEPADS
        auto origin = std::uint64_t(hoshino::clock::origin());
        if (attached.load(std::memory_order_acquire) && until >= origin) {
            constexpr unsigned bits[]{3, 0, 14, 13, 15, 12, 4, 6, 7, 5, 10, 11, 1, 2};
            auto drained = pads.stream.gameplay.through(
                until - origin, [&](nangong::observation e) noexcept -> nangong::result<void> {
                    if (focus && state.apply(e)) {
                        if((e.type==nangong::input_kind::button && e.x) ||
                           (e.type==nangong::input_kind::axis && std::abs(e.x)>9000)) pointer_owner(true);
                        if (e.type == nangong::input_kind::removal) {
                            state = {};
                            reset_edges = true;
                            pressed = released = 0;
                        }
                        if (e.type == nangong::input_kind::button && e.code < std::size(bits)) {
                            auto mask = (1u << bits[e.code]) & ~(keyboard|buttons);
                            if (e.x)
                                pressed |= mask;
                            else
                                released |= mask;
                        }
                    }
                    return {};
                });
            if (!drained)
                failed = true;
            for (unsigned i = 0; i < std::size(bits); ++i)
                if (state.buttons[i])
                    pad.held |= 1u << bits[i];
            for (unsigned i = 0; i < 4; ++i)
                pad.axes[i] =
                    std::uint8_t(std::clamp(128 + (i % 2 ? -1 : 1) * state.axes[i] * 128 / 32767, 0, 255));
            if (state.axes[4] > 16383)
                pad.held |= 1u << 8;
            if (state.axes[5] > 16383)
                pad.held |= 1u << 9;
        }
#endif
        // Gamepad inversion must never invert keyboard arrows.
        if(prefs.invert_y && pc::playing(mode)) pad.axes[3]=std::uint8_t(std::min(255,256-int(pad.axes[3])));
        input_packet impulse{};
        auto drained_mouse=raw.gameplay.through(until,[&](nangong::observation e) noexcept -> nangong::result<void> {
            if(e.type!=nangong::input_kind::mouse || !focus || minimized || debug || e.time<=ignore_through) return {};
            int wheel=e.code&0x400?e.low:0;
            if(e.code || std::abs(std::int64_t(e.x))+std::abs(std::int64_t(e.y))>2) gamepad=false;
            if(pc::playing(mode)) {
                pc::motion(impulse,e.flags&1?0:e.x,e.flags&1?0:e.y,wheel,prefs.sensitivity,prefs.mouse_y);
                if(mode==context::swing) {
                    if(e.code&1) charging=true;
                    if((e.code&2) && charging) {charging=false;impulse.axes[1]=0;}
                } else {
                    auto button=[&](unsigned mask,unsigned bit) {
                        if((e.code&mask) && !(buttons&bit)) {buttons|=bit;pressed|=bit&~(pad.held|keyboard);}
                        if((e.code&(mask*2)) && (buttons&bit)) {buttons&=~bit;released|=bit&~(pad.held|keyboard);}
                    };
                    button(1,pc::boost);button(4,pc::brake);
                }
            } else {
                scrolling=std::clamp(scrolling+wheel,-1200,1200);
                if(e.code&4) right_down=true;
                if((e.code&8) && std::exchange(right_down,false) && mode!=context::dialogue && mode!=context::movie)
                    impulse.pressed=impulse.released=pc::cancel(mode);
            }
            return {};
        });
        if(!drained_mouse) {raw.gameplay.reset();interrupt(until);}
        pad.held|=buttons;
        auto result = merge(pad, active_keys, prior,mode);
        if (std::exchange(reset_edges, false))
            result = result.held_only();
        result.pressed |= pressed;
        result.released |= released;
        while (head != tail) {
            auto k = queue[head % queue.size()];
            if (k.time > until)
                break;
            ++head;
            if(k.down && !held.test(k.usage)) {
                pc::keyboard single{};single.set(k.usage,true);
                if(merge({},single,0,mode)!=input_packet{}) pointer_owner(false);
            }
            held.set(k.usage,k.down);
            if(!k.down) blocked_keys.set(k.usage,false);
            else if(debug || minimized) blocked_keys.set(k.usage,true);
            auto next = merge(pad, held & ~blocked_keys, result.held,mode);
            next.pressed |= result.pressed;
            next.released |= result.released;
            result = next;
        }
        result.look_x=impulse.look_x;result.look_y=impulse.look_y;result.wheel=impulse.wheel;
        result.pressed|=impulse.pressed;result.released|=impulse.released;
        if(mode==context::swing) {
            if(charging && (result.pressed&(pc::pause|pc::scorecard))) {
                charging=false;reset_charge=true;
            }
            result.cancel_swing=std::exchange(reset_charge,false);
            if(charging) result.axes[1]=255;
            if(!impulse.axes[1]) result.axes[1]=0;
        }
        // PC deviation: a held pad must return to neutral after losing
        // ownership, even when its press and release straddle debug.
        bool inactive=!focus || minimized || debug;
        if(inactive) suppressed|=result.held;
        result.held&=~suppressed;
        result.pressed&=~suppressed;
        result.released&=~suppressed;
        suppressed&=pad.held;
        for(unsigned i=0;i<2;++i) {
            bool neutral=std::abs(int(result.axes[i*2])-128)<24 && std::abs(int(result.axes[i*2+1])-128)<24;
            deflected[i]=!neutral;
            recenter[i]=!neutral && (inactive || recenter[i]);
            if(recenter[i]) result.axes[i*2]=result.axes[i*2+1]=128;
        }
        if(inactive) return {.cancel_swing=result.cancel_swing};
        return result;
    }
};

enum class page { closed, slots, confirm, busy, notice, options };
// The application owns file requests. The simulation stays paused until publication.
// A press belongs to the scene and overlay page that received it.
struct gate_context {
    sim::phase scene{sim::phase::title};
    page overlay{page::closed};
    bool operator==(const gate_context &) const = default;
};
using input_gate = nangong::input_gate<input_packet, gate_context>;
// Co-op deviation: title actions have stable identities even when slots disappear.
}
