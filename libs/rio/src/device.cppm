export module rio:device;
import std;
import hoshino;
export import :mix;

export namespace rio {
enum class device_state { closed, opening, prepared, running, stopping, faulted };
struct histogram {
    std::array<unsigned, 4097> bins{};
    u64 count{}, minimum = ~u64{}, maximum{};
    void record(u64 ns) noexcept {
        ++bins[std::min<u64>(4096, ns / 250)];
        ++count;
        minimum = std::min(minimum, ns);
        maximum = std::max(maximum, ns);
    }
    double percentile(unsigned p) const noexcept {
        u64 n = 0;
        for (unsigned i = 0; i < bins.size(); ++i) {
            n += bins[i];
            if (n * 100 >= count * p)
                return i * .25;
        }
        return 0;
    }
};
struct telemetry {
    histogram mixing, conversion, compute, early, late;
    u64 frequency = hoshino::clock::qpc_frequency(), previous{}, misses{}, callbacks{}, max_frames{};
    u64 ns(u64 ticks) const noexcept {
        return hoshino::clock::ticks_to_ns(ticks, frequency);
    }
    bool record(u64 start, u64 mix, u64 convert, u64 end, unsigned frames, unsigned period) noexcept {
        auto nominal = u64(period) * 1000000000 / rate;
        if (previous) {
            auto delta = ns(start - previous);
            if (delta < nominal)
                early.record(nominal - delta);
            else
                late.record(delta - nominal);
        }
        previous = start;
        ++callbacks;
        max_frames = std::max(max_frames, u64(frames));
        mixing.record(ns(mix));
        conversion.record(ns(convert));
        compute.record(ns(end - start));
        const bool missed = ns(end - start) > nominal;
        misses += missed;
        return missed;
    }
};
inline result<unsigned> writable(unsigned capacity, unsigned padding, bool exclusive) noexcept {
    if (!capacity || (!exclusive && padding > capacity))
        return fail(error::buffer);
    return exclusive ? capacity : capacity - padding;
}
inline result<unsigned> select_device(std::span<const device_info> list, std::wstring_view name) {
    unsigned selected = ~0u;
    for (unsigned i = 0; i < list.size(); ++i)
        if (list[i].id == name)
            return i;
    for (unsigned i = 0; i < list.size(); ++i)
        if (!name.empty() && list[i].name.contains(name)) {
            if (selected != ~0u)
                return fail(error::argument, 0, "ambiguous device");
            selected = i;
        }
    if (selected == ~0u)
        return fail(error::missing);
    return selected;
}
// Only the service thread publishes state. Timing bins are read after joining it.
struct output_device {
    mixer &mix;
    device_info info{};
    telemetry stats{};
    trace_ref trace{};
    std::atomic<device_state> state{};
    std::stop_source shutdown{};
    result<void> status{};
    unsigned fade_in{};
    // The device thread remains the sole mixer consumer even between endpoints.
    [[=hoshino::hot]] result<void> discard(unsigned count) noexcept {
        planar block;
        while(count) {
            auto n=std::min(count,quantum);
            mix.render(block,n)??;
            count-=n;
        }
        return {};
    }
    explicit output_device(mixer &m) : mix(m) {}
    using service = result<void>(output_device &, const device_config &);
    void run(service &serve, const device_config &cfg) {
        state.store(device_state::opening);
        trace = cfg.trace;
        status = serve(*this, cfg);
        state.store(status ? device_state::closed : device_state::faulted);
    }
    // Writes interleaved stereo frames in info.encoding.
    [[=hoshino::hot]] result<void> fill(unsigned frames, std::byte *out,bool fade_out=false) noexcept {
        if (!out || !frames || frames > 65536 || !info.period)
            return fail(error::buffer);
        auto start = hoshino::clock::qpc();
        const u64 starved_before = trace ? mix.counters().starved : 0;
        u64 mix_ticks = 0, convert_ticks = 0;
        planar block;
        for (unsigned pos = 0; pos < frames;) {
            auto n = std::min(quantum, frames - pos);
            auto t = hoshino::clock::qpc();
            mix.render(block, n)??;
            auto mid = hoshino::clock::qpc();
            for(unsigned i=0;i<n && fade_in;++i) {
                float gain=1.f-float(--fade_in)/240;
                block.left[i]*=gain;block.right[i]*=gain;
            }
            if(fade_out) for(unsigned i=0;i<n;++i) {
                float gain=float(frames-pos-i-1)/frames;
                block.left[i]*=gain;block.right[i]*=gain;
            }
            convert(block, n, info.encoding, out + std::size_t(pos) * 2 * width(info.encoding));
            mix_ticks += mid - t;
            convert_ticks += hoshino::clock::qpc() - mid;
            pos += n;
        }
        const auto end = hoshino::clock::qpc();
        if (stats.record(start, mix_ticks, convert_ticks, end, frames, info.period))
            trace.on_trace({trace_kind::deadline_missed, stats.ns(end - start)});
        if (trace)
            if (const auto starved = mix.counters().starved - starved_before)
                trace.on_trace({trace_kind::starved, starved});
        return {};
    }
};
}
