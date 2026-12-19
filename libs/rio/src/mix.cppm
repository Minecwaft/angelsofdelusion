export module rio:mix;
import std;
import hoshino;
export import :stream;
export import :hrtf;

namespace rio::detail {
struct ear {
    alignas(64) float tap[taps]{};
    void build(float az,float el,float gain,float blend) noexcept {
        float x=az*.5f;
        if(x<0) x+=180;
        float y=(el+90)/15;
        float ir[64]{},delay=0;
        for(unsigned j=0;j<2;++j) for(unsigned k=0;k<2;++k) {
            unsigned row=std::min(12u,unsigned(y)+j);
            unsigned index=row==0?0:row==12?1981:1+(row-1)*180+(unsigned(x)+k)%180;
            float a=x-unsigned(x), b=y-unsigned(y);
            float w=(k?a:1-a)*(j?b:1-b);
            auto &m=headphones.grid[index];
            delay+=w*m.delay;
            for(unsigned t=0;t<64;++t) ir[t]+=w*m.ir[t];
        }
        unsigned d=unsigned(delay);
        float f=delay-d;
        for(unsigned t=0;t<64;++t) {
            tap[d+t]+=ir[t]*(1-f)*gain*blend;
            tap[d+t+1]+=ir[t]*f*gain*blend;
        }
        tap[0]+=gain*(1-blend);
    }
};
struct response {
    ear left,right;
    void set(spatial_target t) noexcept {
        float pan=std::sin(t.azimuth*.01745329252f)*std::cos(t.elevation*.01745329252f);
        if(!t.blend) {
            left.tap[0]=t.level*std::sqrt(std::max(0.f,1-pan));
            right.tap[0]=t.level*std::sqrt(std::max(0.f,1+pan));
            return;
        }
        left.build(t.azimuth,t.elevation,t.level,t.blend);
        right.build(-t.azimuth,t.elevation,t.level,t.blend);
    }
    // 112 taps are seven 16-float vectors: seven fused multiply-adds per ear.
    static_assert(taps%16==0);
    stereo apply(const float *p) const noexcept {
        using F=std::simd::vec<float,16>;
        F l(0.f),r(0.f);
        for(unsigned j=0;j<taps;j+=16) {
            auto x=std::simd::partial_load<F>(p+j,16);
            l=x*std::simd::partial_load<F>(left.tap+j,16)+l;
            r=x*std::simd::partial_load<F>(right.tap+j,16)+r;
        }
        return {std::simd::reduce(l),std::simd::reduce(r)};
    }
};
struct filter {
    response from{},to{};
    float history[224]{};
    unsigned pos{},remaining{},tail{};
    void move(spatial_target t) noexcept {
        if(remaining) {
            float f=remaining/480.f;
            for(unsigned k=0;k<112;++k) {
                to.left.tap[k]+=(from.left.tap[k]-to.left.tap[k])*f;
                to.right.tap[k]+=(from.right.tap[k]-to.right.tap[k])*f;
            }
        }
        from=to;
        to={};to.set(t);
        remaining=480;
    }
    stereo process(float sample) noexcept {
        pos=pos?pos-1:111;
        history[pos]=history[pos+112]=sample;
        auto v=to.apply(history+pos);
        if(remaining) {
            auto a=from.apply(history+pos);
            float f=remaining--/480.f;
            v.l+=(a.l-v.l)*f;v.r+=(a.r-v.r)*f;
        }
        return v;
    }
};
}
export namespace rio {
class mixer {
    static_assert(voice_count == std::numeric_limits<u64>::digits);
    controller &ctl;
    statistics stats{};
    u64 active{}, paused{}, stopping{};
    alignas(64) std::array<u64,voice_count> phase{}, age{};
    alignas(64) std::array<unsigned,voice_count> step{}, generation{}, duration{}, progress{};
    alignas(64) std::array<clip_handle,voice_count> source{};
    alignas(64) std::array<unsigned char,voice_count> priority{};
    alignas(64) std::array<bus,voice_count> group{};
    alignas(64) std::array<stereo,voice_count> initial{}, target{}, last{};
    struct tail {
        stereo value;
        unsigned bank, left;
        bus channel;
    };
    std::array<tail,voice_count> releases{};
    u64 spatial{}, releasing{};
    std::array<detail::filter,voice_count> filters{};
    float ceiling;
    float volumes[3]{1, 1, 1};
    struct bus_ramp {float target{},step{};unsigned left{};};
    bus_ramp ramps[3]{};
    unsigned fading_buses{};
    // The bus gain voices apply while rendering: 1 for a fading bus, whose voices render into
    // bus_mix and get the per-sample ramp in one pass per block.
    float voice_volume[3]{1, 1, 1};
    planar bus_mix[2];
    static constexpr u64 bit(unsigned i) noexcept { return u64(1) << i; }
    stereo gains(unsigned i) const noexcept {
        if (!duration[i] || progress[i] >= duration[i])
            return target[i];
        float f = float(progress[i]) / float(duration[i]);
        auto a = initial[i], b = target[i];
        return {a.l + (b.l - a.l) * f, a.r + (b.r - a.r) * f};
    }
    struct ramp {
        stereo from, delta;
        unsigned base;
        float inv;
        stereo at(unsigned j) const noexcept {
            float t = float(base + j) * inv;
            return {from.l + delta.l * t, from.r + delta.r * t};
        }
    };
    ramp ramp_of(unsigned i) const noexcept {
        if (!duration[i])
            return {target[i], {}, 0, 0.f};
        auto a = initial[i], b = target[i];
        return {a, {b.l - a.l, b.r - a.r}, progress[i], 1.f / float(duration[i])};
    }
    unsigned choose(command c) const noexcept {
        if (~active)
            return std::countr_zero(~active);
        unsigned best = voice_count;
        for (unsigned i = 0; i < voice_count; ++i) {
            if (group[i] == bus::music || priority[i] > c.priority)
                continue;
            if (best == voice_count || priority[i] < priority[best] || (priority[i] == priority[best] && age[i] < age[best]))
                best = i;
        }
        return best;
    }
    void start(command c, u64 seq) noexcept {
        auto &entry = ctl.registry[c.slot];
        auto i = choose(c);
        if (entry.stream)
            for (u64 m = active; m; m &= m - 1)
                if (ctl.registry[source[std::countr_zero(m)].slot].stream == entry.stream)
                    i = voice_count;
        reply ack{seq, {}, false};
        if (i == voice_count || generation[i] == ~0u)
            ++stats.rejected;
        else {
            if (active & bit(i)) {
                ++stats.steals;
                if (releasing & bit(i))
                    ++stats.tail_overflows;
                releasing |= bit(i);
                releases[i] = {last[i], source[i].generation, 64, group[i]};
            }
            spatial &= ~bit(i);
            if(c.spatial.level>=0) {
                spatial |= bit(i);
                filters[i]={};
                filters[i].to.set(c.spatial);
            }
            active |= bit(i);
            paused &= ~bit(i);
            stopping &= ~bit(i);
            age[i] = seq;
            source[i] = {c.slot, c.generation};
            phase[i] = 0;
            progress[i] = 0;
            step[i] = c.value ? c.value : entry.step;
            priority[i] = c.priority;
            group[i] = c.group;
            target[i] = c.gain;
            duration[i] = c.fade_in;
            initial[i] = c.fade_in ? stereo{} : c.gain;
            last[i] = {};
            ack = {seq, {i, ++generation[i]}, true};
            stats.peak = std::max(stats.peak, u64(std::popcount(active)));
        }
        if (!ctl.respond(ack))
            ++stats.lost_replies;
    }
    void apply(command c, u64 seq) noexcept {
        auto i = c.slot;
        match (c.op) {
            case action::play => {
                start(c, seq);
                return;
            }
            case action::volume => {
                if(c.value) {
                    ramps[i]={c.gain.l,(c.gain.l-volumes[i])/c.value,c.value};
                    fading_buses|=1u<<i;
                } else {
                    fading_buses&=~(1u<<i);volumes[i]=c.gain.l;
                }
                return;
            }
            case action::retire => {
                // Retirement cuts immediately, without a release tail. Fade voices out before retiring.
                for (auto mask = active | releasing; mask; mask &= mask - 1) {
                    unsigned j = std::countr_zero(mask);
                    if ((active & bit(j)) && source[j].generation == c.generation)
                        active &= ~bit(j);
                    if (releases[j].bank == c.generation)
                        releasing &= ~bit(j);
                }
                ctl.retired(c);
                return;
            }
            case _ if (!(active & bit(i)) || generation[i] != c.generation) => { ++stats.stale; }
            case action::spatial => { if (spatial & bit(i)) filters[i].move(c.spatial); }
            case action::pitch => { step[i] = c.value; }
            case action::pause => {
                if (c.value) paused |= bit(i);
                else paused &= ~bit(i);
            }
            case action::gain or action::stop => { ramp(c, i); }
        }
    }
    // One sample of bus b's volume ramp; the ramp ends exactly on its target.
    float advance(unsigned b) noexcept {
        if (fading_buses >> b & 1) {
            auto &r = ramps[b];
            if (--r.left)
                volumes[b] += r.step;
            else {
                volumes[b] = r.target;
                fading_buses &= ~(1u << b);
            }
        }
        return volumes[b];
    }
    void ramp(command c, unsigned i) noexcept {
        if (c.op == action::stop) {
            // A zero-length stop cuts without the 64-frame release tail a steal gets. Pass a
            // short fade (e.g. 64 frames) for a click-free stop.
            if (!c.value || (paused & bit(i))) {
                active &= ~bit(i);
                return;
            }
            stopping |= bit(i);
        } else
            stopping &= ~bit(i);
        initial[i] = gains(i);
        target[i] = c.op == action::stop ? stereo{} : c.gain;
        progress[i] = 0;
        duration[i] = c.value;
    }
    template <class T, unsigned Ch>
    void resident(const T *data, unsigned i, planar &dst, unsigned pos, unsigned n, unsigned end, unsigned wrap,
                  bool loops) noexcept {
        constexpr float scale = std::is_same_v<T, float> ? 1.f : 1.f / 32768;
        auto p = phase[i];
        auto delta = step[i];
        auto volume = voice_volume[unsigned(group[i])];
        auto sample_at = [&](unsigned idx) {
            auto a = data + std::size_t(idx) * Ch;
            return stereo{a[0] * scale, a[Ch - 1] * scale};
        };
        // Steady voices keep a constant gain; only fading voices evaluate the ramp per sample.
        auto mix = [&](auto fading) {
            constexpr bool fades = decltype(fading)::value;
            auto fade = ramp_of(i);
            auto steady = target[i];
            auto gain = [&](unsigned j) {
                if constexpr (fades)
                    return fade.at(j);
                else
                    return steady;
            };
            // A pitch change can leave a fractional phase even at unity.
            if (delta == unity && !(p & (unity - 1))) {
                stereo v{};
                for (unsigned j = 0; j < n; ++j) {
                    auto a = sample_at(unsigned(p >> 16) + j);
                    auto g = gain(j);
                    v = {a.l * g.l * volume, a.r * g.r * volume};
                    dst.left[pos + j] += v.l;
                    dst.right[pos + j] += v.r;
                }
                if (n)
                    last[i] = v;
                phase[i] += u64(n) * unity;
                return;
            }
            auto run = [&](unsigned count, bool boundary) {
                stereo v{};
                for (unsigned j = 0; j < count; ++j) {
                    auto index = unsigned(p >> 16);
                    auto a = sample_at(index);
                    auto b = boundary ? (loops ? sample_at(wrap) : stereo{}) : sample_at(index + 1);
                    auto g = gain(j);
                    v = {detail::sample_source(a.l,b.l,p) * g.l * volume, detail::sample_source(a.r,b.r,p) * g.r * volume};
                    dst.left[pos + j] += v.l;
                    dst.right[pos + j] += v.r;
                    p += delta;
                }
                if (count)
                    last[i] = v;
                if constexpr (fades)
                    fade.base += count;
                pos += count;
            };
            auto interior = u64(end - 1) << 16;
            if (p < interior) {
                auto count = unsigned(std::min<u64>(n, (interior - p + delta - 1) / delta));
                run(count, false);
                n -= count;
            }
            if (n)
                run(n, true);
            phase[i] = p;
        };
        if (duration[i])
            mix(std::true_type{});
        else
            mix(std::false_type{});
    }
    void voice(unsigned i, planar &out, unsigned offset, unsigned count) noexcept {
        auto &data = ctl.registry[source[i].slot];
        const float volume = voice_volume[unsigned(group[i])];
        while (count) {
            unsigned n = duration[i] ? std::min(count, duration[i] - progress[i]) : count;
            auto add = [&](stereo sample, stereo gain, unsigned j) {
                last[i]={sample.l*gain.l*volume,sample.r*gain.r*volume};
                out.left[offset+j]+=last[i].l;
                out.right[offset+j]+=last[i].r;
            };
            if(spatial & bit(i)) {
                auto &f=filters[i];
                auto fade=ramp_of(i);
                auto end=data.loop_end?data.loop_end:data.frames();
                auto limit=u64(end)<<16;
                auto mono=[&](unsigned k) {
                    if(k>=end) {
                        if(!data.loop_end) return 0.f;
                        k=data.loop_start;
                    }
                    auto read=[&](unsigned j) {
                        return data.floating.empty()?float(data.pcm[j])/32768.f:data.floating[j];
                    };
                    return data.channels==1?read(k):.5f*(read(k*2)+read(k*2+1));
                };
                for(unsigned j=0;j<n;++j) {
                    float sample=0;
                    if(phase[i]<limit) {
                        auto k=unsigned(phase[i]>>16);
                        float a=mono(k);
                        sample=detail::sample_source(a,mono(k+1),phase[i]);
                        phase[i]+=step[i];
                        if(phase[i]>=limit && data.loop_end) {
                            phase[i]=detail::wrap_phase(phase[i],limit,data.loop_start);
                        }
                    } else if(++f.tail>=112) {active &= ~bit(i);return;}
                    add(f.process(sample),fade.at(j),j);
                }
            } else if (data.stream) {
                auto fade = ramp_of(i);
                for (unsigned j = 0; j < n; ++j) {
                    stereo sample{};
                    auto p = phase[i] + step[i];
                    auto status = data.stream->read(unsigned(phase[i]), unsigned(p >> 16), sample);
                    if (status == stream_buffer::status::finished) {
                        active &= ~bit(i);
                        return;
                    }
                    if (status == stream_buffer::status::starved)
                        ++stats.starved;
                    else
                        phase[i] = p & 65535;
                    add(sample,fade.at(j),j);
                }
            } else {
                auto end = data.loop_end ? data.loop_end : data.frames();
                u64 limit = u64(end) << 16;
                n = unsigned(std::min<u64>(n, (limit - phase[i] + step[i] - 1) / step[i]));
                auto render = [&]<class T>(const T *ptr) {
                    if (data.channels == 1)
                        resident<T, 1>(ptr, i, out, offset, n, end, data.loop_start, data.loop_end != 0);
                    else
                        resident<T, 2>(ptr, i, out, offset, n, end, data.loop_start, data.loop_end != 0);
                };
                if (data.floating.empty())
                    render(data.pcm.data());
                else
                    render(data.floating.data());
                if (phase[i] >= limit) {
                    if (!data.loop_end) {
                        active &= ~bit(i);
                        return;
                    }
                    phase[i]=detail::wrap_phase(phase[i],limit,data.loop_start);
                }
            }
            if (duration[i] && (progress[i] += n) == duration[i]) {
                duration[i] = progress[i] = 0;
                if (stopping & bit(i)) {
                    active &= ~bit(i);
                    return;
                }
            }
            offset += n;
            count -= n;
        }
    }

  public:
    explicit mixer(controller &owner, mixer_config cfg = {})
        : ctl(owner), ceiling(cfg.ceiling >= 0 && cfg.ceiling <= 1 ? cfg.ceiling : 1) {
        volumes[2] = clip_gain(cfg.master);
    }
    static float clip_gain(float x) noexcept { return x >= 0 && x <= 8 ? x : 0; }
    mixer(const mixer &) = delete;
    // Read only after the device service has stopped.
    statistics counters() const noexcept { return stats; }
    [[=hoshino::hot]] result<void> render(planar &out, unsigned count) noexcept {
        if (count > quantum)
            return fail(error::argument);
        std::fill_n(out.left, count, 0.f);
        std::fill_n(out.right, count, 0.f);
        unsigned pos = 0;
        unsigned budget = ctl.commands.available();
        stats.queue_peak = std::max(stats.queue_peak, u64(budget));
        while (pos < count) {
            command c{};
            while (budget && ctl.take_due(c, stats.frames)) {
                if (c.at < stats.frames)
                    ++stats.late;
                --budget;
                apply(c, ctl.commands.consumed());
            }
            unsigned n = count - pos;
            if (budget)
                n = unsigned(std::min<u64>(n, c.at - stats.frames));
            const unsigned bus_fades = fading_buses & 3;
            for (unsigned b = 0; b < 3; ++b)
                voice_volume[b] = fading_buses >> b & 1 ? 1.f : volumes[b];
            for (auto mask = bus_fades; mask; mask &= mask - 1) {
                auto &m = bus_mix[std::countr_zero(mask)];
                std::fill_n(m.left + pos, n, 0.f);
                std::fill_n(m.right + pos, n, 0.f);
            }
            const u64 rendered = active & ~paused;
            for (auto mask = rendered; mask; mask &= mask - 1) {
                const unsigned i = std::countr_zero(mask), b = unsigned(group[i]);
                voice(i, bus_fades >> b & 1 ? bus_mix[b] : out, pos, n);
            }
            for (auto mask = bus_fades; mask; mask &= mask - 1) {
                const unsigned b = std::countr_zero(mask);
                const auto &m = bus_mix[b];
                for (unsigned j = pos; j < pos + n; ++j) {
                    const float v = advance(b);
                    out.left[j] += m.left[j] * v;
                    out.right[j] += m.right[j] * v;
                }
                // Release tails start from last[], which must carry the bus gain.
                for (auto voices = rendered; voices; voices &= voices - 1) {
                    const unsigned i = std::countr_zero(voices);
                    if (unsigned(group[i]) == b)
                        last[i] = {last[i].l * volumes[b], last[i].r * volumes[b]};
                }
            }
            for (auto mask = releasing; mask; mask &= mask-1) {
                unsigned i=std::countr_zero(mask);
                auto &t=releases[i];
                // A muted bus discards its tails permanently.
                if(volumes[unsigned(t.channel)]) {
                    for (unsigned j = 0; j < n && t.left; ++j) {
                        float f = float(t.left--) / 64;
                        out.left[pos + j] += f * t.value.l;
                        out.right[pos + j] += f * t.value.r;
                    }
                    if(t.left) continue;
                }
                releasing &= ~bit(i);
            }
            if (fading_buses & 4)
                for (unsigned j = pos; j < pos + n; ++j) {
                    const float v = advance(2);
                    out.left[j] = limit(out.left[j] * v, ceiling);
                    out.right[j] = limit(out.right[j] * v, ceiling);
                }
            else
                for (unsigned j = pos; j < pos + n; ++j) {
                    out.left[j] = limit(out.left[j] * volumes[2], ceiling);
                    out.right[j] = limit(out.right[j] * volumes[2], ceiling);
                }
            pos += n;
            stats.frames += n;
        }
        ctl.publish_time(stats.frames);
        return {};
    }
    [[=hoshino::hot]] result<void> render_block(std::span<float> out) noexcept {
        if (out.size() % 2)
            return fail(error::argument);
        planar scratch;
        while (!out.empty()) {
            unsigned n = unsigned(std::min<std::size_t>(quantum, out.size() / 2));
            render(scratch, n)??;
            for (unsigned i = 0; i < n; ++i) {
                out[i * 2] = scratch.left[i];
                out[i * 2 + 1] = scratch.right[i];
            }
            out = out.subspan(2 * n);
        }
        return {};
    }
    // Only after joining the audio service. No further playback survives shutdown.
    void quiesce() noexcept {
        active = 0;
        command c{};
        while (ctl.commands.pop(c))
            if (c.op == action::retire)
                apply(c, 0);
            else if (c.op == action::play)
                (void)ctl.replies.push_one({ctl.commands.consumed(), {}, false});
        releasing = 0;
        ctl.last = stats.frames;
    }
};
}
