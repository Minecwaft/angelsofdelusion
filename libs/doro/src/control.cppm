export module doro:control;
import std;
import hoshino;
import :api;
import :wire;
import :produce;
import :runtime;

export namespace doro {
[[nodiscard]] result start(options = {});
[[nodiscard]] result flush();
[[nodiscard]] result stop();
statistics stats();
void set_level(level) noexcept;
}

// Read-only observers for tests and benchmarks. They expose state without exporting the
// producer structures themselves.
namespace doro::testing {
enum class clock_kind : unsigned char { qpc, tsc, tsc_mapped };
clock_kind clock() noexcept;
// Cursors of the calling thread's slot. Both are zero when the thread holds no slot.
std::uint64_t published() noexcept;
std::uint64_t consumed() noexcept;
}

namespace doro::detail {
ticket *calling_ticket() noexcept;
}

namespace doro {
using namespace detail;
namespace {
unsigned long writer_main(void *s) {
    static_cast<session *>(s)->run();
    return 0;
}
result open_sinks(session &s, const options &o) noexcept {
    if (o.console) {
        s.console.emplace(open_console_sink()??);
        s.sinks.push_back({sink_ref::bind(*s.console)});
    }
    if (!o.file.empty()) {
        if (auto ring = open_ioring_sink(o.file)) {
            s.ioring = std::move(*ring);
            s.sinks.push_back({sink_ref::bind(*s.ioring)});
        } else {
            s.file.emplace(open_file_sink(o.file)??);
            s.sinks.push_back({sink_ref::bind(*s.file)});
        }
    }
    if (o.sink)
        s.sinks.push_back({o.sink});
    return {};
}
}

result start(options o) {
    auto &rt = process.value;
    hoshino::win32::scoped_lock lock(rt.controls);
    if (rt.running)
        return std::unexpected(std::make_error_code(std::errc::operation_in_progress));
    if (!validate(o) || (!o.console && o.file.empty() && !o.sink))
        return std::unexpected(std::make_error_code(std::errc::invalid_argument));
    if (!sites_addressable())
        return std::unexpected(std::make_error_code(std::errc::value_too_large));
    if (!reserve_ticket_slot())
        return std::unexpected(std::make_error_code(std::errc::too_many_files_open));
    std::unique_ptr<session> s{new (std::nothrow) session(o, rt.generation + 8)};
    if (!s || !s->allocated() || !rt.leases.reserve(s->count))
        return std::unexpected(std::make_error_code(std::errc::not_enough_memory));
    rt.generation += 8;
    s->wake = hoshino::win32::make_event()??;
    open_sinks(*s, o)??;
    for (std::size_t i = 0; i < s->count; ++i) {
        auto &q = s->rings[i];
        q.control = &rt.leases[i];
        auto &lane = *q.control;
        lane.bytes = q.bytes;
        lane.mask = s->capacity - 1;
        q.mask = lane.mask;
        lane.full.store(0, relaxed);
        lane.oversized.store(0, relaxed);
        lane.published.store(0, relaxed);
        lane.consumed.store(0, relaxed);
        lane.state.store(slot_state::make(s->epoch, on_open<slot_mode::closed>()), release);
    }
    const bool tsc = s->clock.open(o.clock);
    config.tsc_enabled.store(tsc, release);
    config.linear_tsc.store(s->mirrored && tsc, release);
    s->worker = hoshino::win32::start_thread(writer_main, s.get(), L"doro writer")??;
    current = s.get();
    rt.running = std::move(s);
    // A first-use call from a previous session may still be backing out of a closed gate.
    config.open_epoch.store(rt.running->epoch | std::uint64_t{config.linear_tsc.load(acquire)}, release);
    registration.fetch_and(~shutting, release);
    config.threshold.store(std::to_underlying(o.threshold), release);
    return {};
}
void set_level(level l) noexcept {
    auto &rt = process.value;
    hoshino::win32::scoped_lock lock(rt.controls);
    if (rt.running)
        config.threshold.store(std::to_underlying(l), release);
}
statistics stats() {
    auto &rt = process.value;
    hoshino::win32::scoped_lock lock(rt.controls);
    if (!rt.running)
        return rt.last;
    (void)rt.running->barrier(session::control::sample);
    return rt.running->measured;
}
result flush() {
    auto &rt = process.value;
    hoshino::win32::scoped_lock lock(rt.controls);
    return rt.running ? rt.running->barrier(session::control::flush) : result{};
}
namespace {
// Serializes against the TLS detach callback in rings.cpp through the same guard word.
std::uint64_t closed_state(std::uint64_t current_word, std::uint64_t epoch) noexcept {
    return match (slot_state{current_word}) -> std::uint64_t {
        case {.free_slot: _} => slot_state::make(epoch, on_close<slot_mode::free_slot>());
        case {.idle: _} => slot_state::make(epoch, on_close<slot_mode::idle>());
        case {.retired: _} => slot_state::make(epoch, on_close<slot_mode::retired>());
        case {.closed: _} => slot_state::make(epoch, slot_mode::closed);
    };
}
}
result stop() {
    auto &rt = process.value;
    hoshino::win32::scoped_lock lock(rt.controls);
    if (!rt.running)
        return {};
    auto &s = *rt.running;
    config.threshold.store(std::to_underlying(level::off), release);
    registration.fetch_or(shutting, acq_rel);
    config.open_epoch.store(0, release);
    while (registration.load(acquire) != shutting)
        hoshino::win32::yield();
    // The Windows asymmetric fence orders pin publication against epoch closure on every CPU.
    hoshino::win32::flush_process_write_buffers();
    for (std::size_t i = 0; i < s.count; ++i) {
        auto &lane = *s.rings[i].control;
        for (;;) {
            {
                detach_lock guard;
                auto owner = lane.owner.load(acquire);
                if (!owner || !(owner->position.load(acquire) & 1)) {
                    lane.owner.store(nullptr, release);
                    lane.state.store(closed_state(lane.state.load(acquire), s.epoch), release);
                    break;
                }
            }
            hoshino::win32::yield();
        }
    }
    auto r = s.barrier(session::control::stop);
    hoshino::win32::join(s.worker.get());
    rt.last = s.snapshot();
    current = nullptr;
    rt.running.reset();
    return r;
}
}

namespace doro::testing {
clock_kind clock() noexcept {
    using namespace detail;
    if (config.linear_tsc.load(acquire))
        return clock_kind::tsc_mapped;
    return config.tsc_enabled.load(acquire) ? clock_kind::tsc : clock_kind::qpc;
}
std::uint64_t published() noexcept {
    auto *t = detail::calling_ticket();
    auto *lane = t ? t->control : nullptr;
    return lane ? lane->published.load(detail::acquire) : 0;
}
std::uint64_t consumed() noexcept {
    auto *t = detail::calling_ticket();
    auto *lane = t ? t->control : nullptr;
    return lane ? lane->consumed.load(detail::acquire) : 0;
}
}
