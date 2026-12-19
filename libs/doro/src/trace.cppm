export module doro:trace;
import std;
import hoshino;
import :macros;

export namespace doro {
template <hoshino::trace_event Event> struct trace_sink {
    inline void on_trace(const Event &event) noexcept {
        const std::string_view what = hoshino::message(event.kind);
        match (hoshino::level_of(event.kind)) {
            case hoshino::trace_level::trace => { doro::TRACE!(what, event); }
            case hoshino::trace_level::debug => { doro::DEBUG!(what, event); }
            case hoshino::trace_level::info => { doro::LOG!(what, event); }
            case hoshino::trace_level::warning => { doro::WARN!(what, event); }
            case hoshino::trace_level::error => { doro::ERROR!(what, event); }
        };
    }
};
// One stateless sink per event type serves every holder.
template <hoshino::trace_event Event> inline trace_sink<Event> trace_sink_instance{};
template <hoshino::trace_event Event> inline hoshino::trace_ref<Event> trace() noexcept {
    return hoshino::trace_ref<Event>::bind(trace_sink_instance<Event>);
}

template <class Stats> inline void log_stats(std::string_view what, const Stats &stats) noexcept {
    doro::LOG!(what, stats);
}
}
