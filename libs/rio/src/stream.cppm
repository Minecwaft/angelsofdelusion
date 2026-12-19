export module rio:stream;
import std;
import hoshino;
export import :types;

export namespace rio {
using hoshino::spsc;
namespace detail {
inline float sample_source(float a,float b,u64 phase) noexcept {
    return a+(b-a)*(float(phase & (unity-1))/unity);
}
inline u64 wrap_phase(u64 phase,u64 limit,unsigned loop_start) noexcept {
    const u64 start=u64(loop_start)<<16;
    return start+(phase-limit)%(limit-start);
}
}
enum class stream_state { feeding, eof, cancelled, failed };
class stream_buffer {
    spsc<pcm16, 8192> ring;
    std::atomic<stream_state> state_{};

  public:
    static constexpr unsigned capacity = 8192;
    unsigned buffered() const noexcept { return ring.available(); }
    stream_state state() const noexcept { return state_.load(std::memory_order_acquire); }
    bool push(std::span<const pcm16> frames) noexcept {
        return state() == stream_state::feeding && ring.push(frames);
    }
    void finish(stream_state reason = stream_state::eof) noexcept {
        state_.store(reason, std::memory_order_release);
    }
    enum class status { sample, starved, finished };
    // Keep both interpolation taps until the phase can actually advance.
    status read(unsigned fraction, unsigned advance, stereo &out) noexcept {
        bool final = state() != stream_state::feeding;
        pcm16 a{}, b{}, test{};
        if (!ring.peek(a))
            return final ? status::finished : status::starved;
        if (!ring.peek(b, 1) && !final)
            return status::starved;
        if (advance > 2 && !ring.peek(test, advance - 1) && !final)
            return status::starved;
        out = {detail::sample_source(a.l,b.l,fraction)/32768.f,
               detail::sample_source(a.r,b.r,fraction)/32768.f};
        if (advance)
            ring.drop(final ? std::min(advance, buffered()) : advance);
        return status::sample;
    }

  private:
    // A feeder thread decodes into the ring and ends the stream. The mixer only reads.
    static void feed(stream_buffer &b) noexcept {
        const pcm16 frames[1]{};
        if (b.buffered() < capacity && !b.push(frames))
            b.finish(stream_state::failed);
        b.finish();
    }
    static void mix(stream_buffer &b) noexcept {
        stereo out{};
        (void)b.read(unity / 2, 2, out);
    }

  public:
    static consteval bool check_handoff() {
        return hoshino::shared_access(^^feed, ^^mix, {^^stream_buffer::ring, ^^stream_buffer::state_},
                                      {^^stream_buffer::state_});
    }
};
[[=std::meta::effects::at_end]] static_assert(stream_buffer::check_handoff());
struct clip {
    std::span<const std::int16_t> pcm{};
    std::span<const float> floating{};
    stream_buffer *stream{};
    unsigned channels = 2, loop_start{}, loop_end{}, step = unity;
    unsigned frames() const noexcept { return unsigned((pcm.empty() ? floating.size() : pcm.size()) / channels); }
    bool valid() const noexcept {
        if (!step || step > 16 * unity || !channels || channels > 2)
            return false;
        if (stream)
            return pcm.empty() && floating.empty() && !loop_end && !loop_start && channels == 2;
        auto n = pcm.size() + floating.size();
        return pcm.empty() != floating.empty() && n <= 0xffffffffull && n % channels == 0 &&
               ((!loop_end && !loop_start) || (loop_start < loop_end && loop_end <= frames()));
    }
};
class owned_clip {
    std::vector<float> storage;
    unsigned length{}, channels{}, start{}, end{};

  public:
    result<void> assign(std::span<const float> data, unsigned ch, unsigned a = 0, unsigned b = 0) {
        if (!clip{{}, data, nullptr, ch, a, b}.valid())
            return fail(error::argument);
        for (auto x : data)
            if (!std::isfinite(x) || std::abs(x) > 1)
                return fail(error::format);
        length = unsigned(data.size());
        channels = ch;
        start = a;
        end = b;
        storage.assign(data.begin(), data.end());
        storage.resize(std::size_t(length) + 8 * ch);
        if (b == length / ch)
            for (unsigned i = 0; i < 8 * ch; ++i)
                storage[std::size_t(length) + i] = storage[a * ch + i % ((b - a) * ch)];
        return {};
    }
    clip view() const noexcept { return {{}, std::span(storage).first(length), nullptr, channels, start, end}; }
};
// Clockwise degrees from forward, elevation above the horizon. Negative level bypasses DSP.
struct spatial_target {
    float azimuth{}, elevation{}, level{-1}, blend{};
    bool valid() const noexcept {
        return azimuth>=-180 && azimuth<=180 && elevation>=-90 && elevation<=90 &&
               level>=0 && level<=1 && blend>=0 && blend<=1;
    }
    bool operator==(const spatial_target &) const = default;
};
struct play_request {
    clip_handle source;
    stereo gain{1, 1};
    unsigned step{};
    unsigned char priority = 128;
    bus group = bus::effects;
    unsigned char fade_in{};
    spatial_target spatial{};
};
enum class action : unsigned char { play, stop, gain, pitch, volume, retire, pause, spatial };
struct command {
    u64 at{};
    unsigned slot{}, generation{};
    stereo gain{};
    unsigned value{};
    action op{};
    unsigned char priority{};
    bus group{};
    unsigned char fade_in{};
    spatial_target spatial{};
};
struct reply {
    u64 sequence;
    voice_handle voice;
    bool accepted;
};
static_assert(sizeof(command) <= 64 && std::is_trivially_copyable_v<command> && sizeof(reply) <= 64);
class mixer;
class controller {
    friend class mixer;
    static constexpr unsigned clip_limit=256,queue_limit=1024,retire_reserve=8;
    struct lease {
        unsigned generation{};
        u64 pending{};
        bool reusable(u64 done) const noexcept { return !generation || (pending && pending <= done); }
    };
    std::array<clip, clip_limit> registry{};
    std::array<lease, clip_limit> leases{};
    spsc<command, queue_limit> commands;
    spsc<reply, queue_limit> replies;
    std::atomic<u64> complete{}, clock{};
    unsigned next_bank{}, outstanding{};
    u64 last{}, epoch{};
    bool bank_closed{};
    static bool valid_gain(stereo g) noexcept { return g.l >= 0 && g.r >= 0 && g.l <= 8 && g.r <= 8; }
    result<u64> submit(command c, bool lifecycle = false) noexcept {
        if (c.at < last)
            return fail(error::order);
        if (!commands.push(std::span(&c, 1), lifecycle ? 0 : retire_reserve))
            return fail(error::full);
        last = c.at;
        return commands.sequence();
    }

  public:
    u64 now() const noexcept { return clock.load(std::memory_order_acquire); }
    u64 earliest() const noexcept { return std::max(last, now()); }
    u64 completed_epoch() const noexcept { return complete.load(std::memory_order_acquire); }
    bool can_submit(unsigned n) const noexcept {
        constexpr auto limit=queue_limit-retire_reserve;
        return n<=limit && commands.available()<=limit-n;
    }
    bool poll(reply &r) noexcept {
        if (!replies.pop(r))
            return false;
        --outstanding;
        return true;
    }
    bool can_retire() const noexcept { return commands.available() < queue_limit; }
    bool can_play() const noexcept { return outstanding < queue_limit; }
    unsigned free_slots() const noexcept {
        unsigned n = 0;
        auto done = completed_epoch();
        for (auto &l : leases)
            n += l.reusable(done);
        return n;
    }
    result<bank_handle> begin_bank() noexcept {
        if (next_bank == ~0u)
            return fail(error::full);
        bank_closed=false;
        return bank_handle{++next_bank};
    }
    result<clip_handle> attach(bank_handle bank, clip data) noexcept {
        if (!bank.generation || bank.generation != next_bank || !data.valid())
            return fail(error::argument);
        if (bank_closed) return fail(error::stale);
        auto done = completed_epoch();
        for (unsigned i = 0; i < leases.size(); ++i) {
            auto &l = leases[i];
            if (!l.reusable(done))
                continue;
            l = {bank.generation, 0};
            registry[i] = data;
            return clip_handle{i, bank.generation};
        }
        return fail(error::full);
    }
    [[=std::meta::effects::modifies_object, = std::meta::effects::performs{std::meta::effect_class::fence},
      = hoshino::hot]] result<u64> play(play_request p, u64 at) noexcept {
        auto [slot, gen] = p.source;
        if (!gen || slot >= leases.size() || leases[slot].generation != gen || leases[slot].pending)
            return fail(error::stale);
        if (p.spatial.level != -1 && (!p.spatial.valid() || registry[slot].stream)) return fail(error::argument);
        if (!valid_gain(p.gain) || p.step > unity * 16 || unsigned(p.group) > 1)
            return fail(error::argument);
        // Reserve the reverse queue before publishing a request.
        if (!can_play())
            return fail(error::full);
        auto id =
            submit({at, slot, gen, p.gain, p.step, action::play, p.priority, p.group, p.fade_in, p.spatial})??;
        ++outstanding;
        return id;
    }
    [[=std::meta::effects::modifies_object, = std::meta::effects::performs{std::meta::effect_class::fence},
      = hoshino::hot]] result<u64> change(voice_handle h, action op, u64 at, unsigned value = 0,
                                          stereo gain = {}) noexcept {
        if (h.slot >= voice_count || !h.generation || !valid_gain(gain) ||
            (op == action::pitch && (!value || value > 16 * unity)) ||
            (op != action::stop && op != action::gain && op != action::pitch && op != action::pause))
            return fail(error::argument);
        return submit({at, h.slot, h.generation, gain, value, op});
    }
    [[=hoshino::hot]] result<u64> spatialize(voice_handle h, spatial_target target, u64 at) noexcept {
        if (h.slot>=voice_count || !h.generation || !target.valid()) return fail(error::argument);
        return submit({.at=at,.slot=h.slot,.generation=h.generation,.op=action::spatial,.spatial=target});
    }
    result<u64> volume(unsigned index, float gain, u64 at,unsigned ramp_frames=0) noexcept {
        if (index > 2 || !valid_gain({gain, gain}))
            return fail(error::argument);
        return submit({at, index, 0, {gain, gain}, ramp_frames, action::volume});
    }
    result<u64> retire_generation(bank_handle bank) noexcept {
        auto first = std::ranges::find(leases, bank.generation, &lease::generation);
        if (!bank.generation || first == leases.end() || first->pending || epoch == ~u64{})
            return fail(error::stale);
        auto next = epoch + 1;
        submit({earliest(), unsigned(next >> 32), bank.generation, {}, unsigned(next), action::retire}, true)
            ??;
        epoch = next;
        // Only the newest bank accepts attachments. Seal it after successful publication.
        if (bank.generation == next_bank) bank_closed=true;
        for (auto &l : std::ranges::subrange(first, leases.end()))
            if (l.generation == bank.generation)
                l.pending = epoch;
        return epoch;
    }

  private:
    bool take_due(command &c, u64 frames) noexcept {
        if (!commands.peek(c) || c.at > frames) return false;
        commands.drop();
        return true;
    }
    bool respond(reply response) noexcept { return replies.push_one(response); }
    void retired(command c) noexcept {
        complete.store((u64(c.slot) << 32) | c.value, std::memory_order_release);
    }
    void publish_time(u64 frames) noexcept { clock.store(frames, std::memory_order_release); }

    // Audit the actual handoff operations here where their member paths
    // are visible, independently of borrowed clip and output samples.
    static void submit_commands(controller &c) noexcept {
        (void)c.submit({.at=c.earliest()});
        (void)c.completed_epoch();
        reply response{};
        (void)c.poll(response);
    }
    static void render_commands(controller &c) noexcept {
        command current{};
        if (c.take_due(current, quantum)) {
            (void)c.respond({c.commands.consumed(), {}, false});
            c.retired(current);
        }
        c.publish_time(quantum);
    }

  public:
    static consteval bool check_handoff() {
        using c = controller;
        return decltype(c::commands)::check_handoff() && decltype(c::replies)::check_handoff() &&
               hoshino::shared_access(^^submit_commands, ^^render_commands,
            {^^c::commands, ^^c::replies, ^^c::clock, ^^c::complete},
            {^^c::registry, ^^c::last, ^^c::outstanding, ^^c::leases},
            {^^c::clock, ^^c::complete});
    }
};
[[=std::meta::effects::at_end]] static_assert(controller::check_handoff());
}
