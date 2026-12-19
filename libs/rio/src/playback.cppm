export module rio:playback;
import std;
import hoshino;
import :types;
import :stream;

export namespace rio {
struct timed_event {
    unsigned tick{}, sequence{}, resource{}, generation{};
    stereo gain{1, 1};
    unsigned step{};
    unsigned char priority = 128;
    action op = action::play;
    voice_handle voice{};
    unsigned duration{};
    bus group = bus::effects;
};
static_assert(sizeof(timed_event) <= 64 && alignof(timed_event) <= 64);
// Schedule confirmed cues once. Rollback can replay a tick but cannot retract audio.
struct timeline {
    u64 origin{}, last{};
    unsigned generation{}, frames_per_tick = rate / 60;
    bool seen{};
    inline void reset(unsigned gen, u64 frame, unsigned tick_frames = rate / 60) noexcept {
        *this = {frame, 0, gen, tick_frames, false};
    }
    [[=hoshino::hot]] inline result<u64> confirm(controller &control, timed_event e, clip_handle clip, unsigned confirmed_through,
                                          spatial_target spatial = {}) noexcept {
        if (e.tick > confirmed_through)
            return fail(error::order);
        if (e.generation != generation || !generation)
            return fail(error::stale);
        auto key = (u64(e.tick) << 32) | e.sequence;
        if (seen && key <= last)
            return u64{};
        auto at = origin + u64(e.tick) * frames_per_tick;
        if (at < origin)
            return fail(error::order);
        auto sent = e.op == action::play
                        ? control.play({clip, e.gain, e.step, e.priority, e.group, 0, spatial}, at)
                        : control.change(e.voice, e.op, at, e.op == action::pitch ? e.step : e.duration, e.gain);
        if (sent) {
            last = key;
            seen = true;
        }
        return sent;
    }
};

template <class D>
concept stream_decoder = requires(D &d, std::span<std::int16_t> pcm) {
    { static_cast<bool>(d.pull(pcm)) };
    { static_cast<unsigned>(*d.pull(pcm)) };
    d.rewind();
    { d.pitch_step() } -> std::convertible_to<unsigned>;
};
// A job names one stream. valid() rejects it before a worker starts; open() runs on the worker
// and returns an optional decoder (empty fails the stream).
template <class J>
concept stream_job = std::copy_constructible<J> && requires(const J &j) {
    { j.valid() } -> std::convertible_to<bool>;
    { *j.open() } -> stream_decoder;
};
struct watermarks {
    unsigned low = 2048, start = 4096, high = 8192;
    inline bool valid() const { return low >= 16 && low < start && start <= high && high <= stream_buffer::capacity; }
};
// One worker per stream slot. Only the decoder waits for work. A finished job can be reused after
// the mixer releases the previous stream's lease.
template <stream_job Job> class feeder {
    enum class phase { idle, decoding, shutdown };
    std::atomic<phase> work{};
    std::atomic<bool> primed{}, cancelled{};
    std::optional<stream_buffer> ring_storage{std::in_place};
    std::optional<Job> job;
    unsigned step{};
    watermarks limits{};
    std::jthread worker;

    void decode() {
        auto &ring = buffer();
        auto decoder = job->open();
        if (!decoder) {
            ring.finish(stream_state::failed);
            return;
        }
        step = decoder->pitch_step();
        std::array<std::int16_t, 1024> pcm{};
        std::array<pcm16, 512> frames{};
        while (!cancelled.load()) {
            if (ring.buffered() >= limits.high) {
                while (!cancelled.load() && ring.buffered() > limits.low)
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            unsigned n = std::min(512u, limits.high - ring.buffered());
            auto got = decoder->pull(std::span(pcm).first(n * 2));
            if (!got) {
                ring.finish(stream_state::failed);
                break;
            }
            const unsigned count = static_cast<unsigned>(*got);
            if (!count) {
                if (loop.load()) {
                    decoder->rewind();
                    continue;
                }
                ring.finish();
                break;
            }
            for (unsigned i = 0; i < count; ++i)
                frames[i] = {pcm[2 * i], pcm[2 * i + 1]};
            if (!ring.push(std::span(frames).first(count))) {
                ring.finish(stream_state::failed);
                break;
            }
            if (!primed.load() && ring.buffered() >= limits.start) {
                primed.store(true);
                primed.notify_one();
            }
        }
        if (cancelled.load())
            ring.finish(stream_state::cancelled);
    }
    void dispatch() {
        for (;;) {
            work.wait(phase::idle);
            if (work.load() == phase::shutdown) return;
            decode();
            primed.store(true);
            primed.notify_one();
            work.store(phase::idle);
            work.notify_one();
        }
    }

  public:
    bank_handle bank{};
    clip_handle clip{};
    u64 retirement{};
    std::atomic<bool> loop{};
    feeder() : worker([this] { dispatch(); }) {}
    stream_buffer &buffer() noexcept { return *ring_storage; }
    bool idle() const noexcept { return work.load() == phase::idle; }
    bool ready() const noexcept { return primed.load(); }
    // The caller acquires primed before reading the published pitch.
    unsigned pitch_step() const noexcept { return step; }
    // The job's resources (a disc, a file) must outlive the worker's use: cancel() or the
    // destructor joins it.
    result<void> start(Job next, watermarks marks = {}) {
        if (!next.valid() || !marks.valid()) return fail(error::argument);
        if (!idle()) return fail(error::busy);
        limits = marks;
        job.emplace(std::move(next));
        ring_storage.emplace();
        primed = false;
        cancelled = false;
        work.store(phase::decoding);
        work.notify_one();
        return {};
    }
    void request_cancel() noexcept { cancelled = true; }
    // Offline playback, tests and shutdown only.
    void wait_ready() const { primed.wait(false); }
    void cancel() {
        request_cancel();
        work.wait(phase::decoding);
    }
    ~feeder() {
        cancel();
        work.store(phase::shutdown);
        work.notify_one();
        worker.join();
    }
};

template <stream_job Job> class tracks {
    std::array<feeder<Job>, 2> slots;
    feeder<Job> *current{}, *pending{};

    result<feeder<Job> *> reserve(std::derived_from<controller> auto &ctl, bool loop) {
        collect(ctl);
        if (pending) return fail(error::busy);
        for (auto &slot : slots) {
            if (&slot == current || slot.bank.generation || !slot.idle()) continue;
            slot.loop.store(loop);
            return &slot;
        }
        return fail(error::busy);
    }
    result<void> retire(controller &ctl) {
        if (current) {
            if (!ctl.can_retire()) return fail(error::full);
            current->retirement = ctl.retire_generation(current->bank)??;
            current->request_cancel();
            current = nullptr;
        }
        return {};
    }

  public:
    void collect(std::derived_from<controller> auto &ctl) {
        for (auto &slot : slots) {
            if (&slot == current || &slot == pending || !slot.bank.generation) continue;
            if (!slot.retirement) {
                auto epoch = ctl.retire_generation(slot.bank);
                if (!epoch) continue;
                slot.retirement = *epoch;
            }
            if (slot.retirement <= ctl.completed_epoch()) {
                slot.bank = {};
                slot.retirement = 0;
            }
        }
    }
    bool failed() const { return current && current->buffer().state() == stream_state::failed; }
    void repeat(bool value) {
        if (current) current->loop.store(value);
    }
    bool primed(unsigned frames) const {
        return !current || current->buffer().state() != stream_state::feeding || current->buffer().buffered() >= frames;
    }
    void discard() noexcept {
        if (pending) std::exchange(pending, nullptr)->request_cancel();
    }
    result<void> stop(controller &ctl) {
        discard();
        return retire(ctl);
    }
    result<void> prepare(controller &ctl, Job job, bool loop, watermarks marks = {}) {
        auto next = reserve(ctl, loop)??;
        next->start(std::move(job), marks)??;
        pending = next;
        return {};
    }
    bool ready() const noexcept { return pending && pending->ready(); }
    void wait_ready() const pre(pending != nullptr) { pending->wait_ready(); }
    result<u64> commit(std::derived_from<controller> auto &ctl, float gain = .5f) {
        if (!(gain >= 0 && gain <= 8) || !pending) return fail(error::argument);
        if (!ready()) return fail(error::busy);
        if (pending->buffer().state() == stream_state::failed) return fail(error::format);
        if (!ctl.can_submit(2) || !ctl.can_play() || !ctl.free_slots()) return fail(error::full);
        auto bank = ctl.begin_bank()??;
        retire(ctl)??;
        auto next = pending;
        next->clip = ctl.attach(bank, {{}, {}, &next->buffer(), 2, 0, 0, next->pitch_step()})??;
        next->bank = bank;
        pending = nullptr;
        auto started = ctl.play({next->clip, {gain, gain}, 0, 255, bus::music, 128}, ctl.earliest());
        if (!started) {
            next->request_cancel();
            collect(ctl);
            return std::unexpected(started.error());
        }
        current = next;
        return *started;
    }
    // Synchronous control for standalone tools and offline tests.
    result<u64> play(std::derived_from<controller> auto &ctl, Job job, bool loop, float gain = .5f) {
        for (auto &slot : slots)
            if (&slot != current && &slot != pending) slot.cancel();
        prepare(ctl, std::move(job), loop)??;
        wait_ready();
        defer { discard(); };
        return commit(ctl, gain);
    }
};

template <class Point, unsigned Players> struct emitter {
    unsigned owner{Players};
    Point origin{};
    bool follows{}, world{};
};
template <class Point, unsigned Players> struct sound_field {
    static_assert(Players <= 32);
    unsigned focus{Players}, visible{};
    bool headphones{true};
    Point listener{};
    float yaw{};
    std::array<Point, Players> positions{};
    // An empty target (level -1) plays as unpositioned stereo.
    spatial_target locate(emitter<Point, Players> e) const noexcept {
        if (e.owner >= Players || (e.owner == focus && !e.world)) return {};
        auto d = (e.follows ? positions[e.owner] : e.origin) - listener;
        float distance = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        float far = std::max(0.f, distance - 50) / 250;
        float gain = .0625f + .9375f / (1 + far * far);
        if (distance < .001f) return {0, 0, gain, 0};
        float angle = yaw * .01745329252f;
        float c = std::cos(angle), s = std::sin(angle);
        float x = d.x * c - d.y * s, y = d.x * s + d.y * c;
        float azimuth = std::clamp(std::atan2(x, y) * 57.2957795f, -180.f, 180.f);
        float elevation = std::clamp(std::atan2(d.z, std::sqrt(x * x + y * y)) * 57.2957795f, -90.f, 90.f);
        return {azimuth, elevation, gain, headphones ? std::min(1.f, distance / 50) : 0.f};
    }
};
// Bind only after the mixer accepts a positioned voice.
template <class Point, unsigned Players, unsigned Pending = 1024> struct source_tracker {
    using source = emitter<Point, Players>;
    struct binding {
        source origin{};
        spatial_target target{};
        u64 sequence{}, until{};
        voice_handle voice{};
        unsigned epoch{};
    };
    sound_field<Point, Players> field{};
    std::array<binding, Pending> pending{};
    std::array<binding, voice_count> voices{};
    unsigned head{}, tail{};
    // Bumped by the title when a player's marble respawns or is replaced.
    std::array<unsigned, Players> life{};
    u64 refresh{};
    unsigned refresh_frames = rate / 60;
    unsigned life_of(unsigned owner) const noexcept { return owner < Players ? life[owner] : 0; }
    // Records an accepted play request that should follow `origin` until frame `until`.
    void track(const result<u64> &sent, source origin, spatial_target target, u64 until) noexcept {
        if (sent && *sent && target.level >= 0 && tail - head < pending.size())
            pending[tail++ % pending.size()] = {origin, target, *sent, until, {}, life_of(origin.owner)};
    }
    void on_reply(const reply &r) noexcept {
        while (head != tail && pending[head % pending.size()].sequence < r.sequence) ++head;
        auto &next = pending[head % pending.size()];
        if (r.accepted) voices[r.voice.slot] = {};
        if (head != tail && next.sequence == r.sequence) {
            ++head;
            if (r.accepted) {
                next.voice = r.voice;
                voices[r.voice.slot] = next;
            }
        }
    }
    // Ends tracking: following voices stop at the next update and the field resets.
    void reset() noexcept {
        for (auto &v : voices) if (v.sequence) v.until = 0;
        for (auto i = head; i != tail; ++i) pending[i % pending.size()].until = 0;
        field = {};
        refresh = 0;
    }
    // Poll replies (on_reply) first. The focused player is never in `visible`, so it is exempt
    // from the visibility cut: its own moving cues keep playing when the camera switches to it.
    void update(controller &control) noexcept {
        auto now = control.now();
        if (now < refresh) return;
        refresh = now + refresh_frames;
        for (auto &v : voices) if (v.sequence) {
            auto src = v.origin;
            const bool lost = src.follows && (v.epoch != life_of(src.owner) ||
                                              (src.owner != field.focus && !(field.visible & (1u << src.owner))));
            if (!v.until || lost) {
                if (control.change(v.voice, action::stop, control.earliest(), 64)) v = {};
            } else if (now >= v.until) v = {};
            else if (control.can_submit(128)) {
                auto next = field.locate(src);
                if (next.level < 0) next = {0, 0, 1, 0};
                if (next != v.target && control.spatialize(v.voice, next, control.earliest())) v.target = next;
            }
        }
    }
};
}
