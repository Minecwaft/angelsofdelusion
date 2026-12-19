module doro;
import std;
import hoshino;
import :runtime;

namespace doro::detail {
namespace {
// The writer reads and writes a lease only through these functions.
std::uint64_t published_end(const lease &l) noexcept {
    return l.published.load(acquire);
}
void release_bytes(lease &l, std::uint64_t end) noexcept {
    l.consumed.store(end, release);
}
bool recycle_slot(lease &l, std::uint64_t epoch) noexcept {
    auto expected = slot_state::make(epoch, slot_mode::retired);
    return l.state.compare_exchange_strong(expected, slot_state::make(epoch, on_recycle<slot_mode::retired>()), release);
}
std::pair<std::uint64_t, std::uint64_t> drop_counts(const lease &l) noexcept {
    return {l.full.load(relaxed), l.oversized.load(relaxed)};
}
std::uint64_t slot_word(const lease &l) noexcept {
    return l.state.load(acquire);
}

template <std::meta::info Rule> consteval std::vector<slot_mode> domain_of() {
    std::vector<slot_mode> modes;
    template for (constexpr auto e : std::define_static_array(std::meta::enumerators_of(^^slot_mode))) {
        if constexpr (std::meta::can_substitute(Rule, {std::meta::reflect_constant([:e:])}))
            modes.push_back([:e:]);
    }
    return modes;
}
using enum slot_mode;
static_assert(domain_of<^^on_claim>() == std::vector{free_slot});
static_assert(domain_of<^^on_retire>() == std::vector{idle});
static_assert(domain_of<^^on_recycle>() == std::vector{retired});
static_assert(domain_of<^^on_close>() == std::vector{free_slot, idle, retired}); // closed is absorbing
static_assert(domain_of<^^on_open>().size() == std::meta::enumerators_of(^^slot_mode).size());
// A slot that is claimed, retired by its thread's exit and drained is free again.
static_assert(on_recycle<on_retire<on_claim<free_slot>()>()>() == free_slot);
// Only on_open leaves closed, and it starts the next generation from free.
static_assert(on_open<closed>() == free_slot);
// The alternative traits destructure the packed word.
static_assert(match (slot_state{slot_state::make(40, retired)}) -> bool {
    case {.retired: auto generation} => generation == 40;
    case _ => false;
});

// The producer is the real send() with a 12-byte fixed payload; the writer is the real drain
// and recycle. Both reach a lease only through pointers annotated as lease_storage.
struct model_encode {
    template <class W> void operator()(W &w) const noexcept {
        const std::uint32_t values[3]{1, 2, 3};
        put_scalar(w, values);
    }
};
consteval bool writes(std::span<const std::meta::effect> fx, std::meta::info member) {
    using namespace std::meta;
    for (const auto &e : fx)
        if (e.kind == effect_kind::write || e.kind == effect_kind::leak)
            for (auto step : e.steps())
                if (step.kind == step_kind::member && step.member == member)
                    return true;
    return false;
}
// The session's own allocation (made by start()), disjoint from the producers' static tickets
// and configuration: a region never designates untagged static storage.
struct session_storage;
consteval bool only_cursor_conflicts() {
    using namespace std::meta;
    auto producer = effects_of(^^send<false, model_encode>);
    auto own = [](effect e) {
        if (e.root == root_kind::implicit_object || e.root == root_kind::parameter) {
            e.root = root_kind::region;
            e.entity = ^^session_storage;
        }
        return e;
    };
    auto writer = remap(effects_of(^^session::drain), own);
    writer.append_range(remap(effects_of(^^session::recycle), own));
    if (has_unknown_effects(producer) || has_unknown_effects(writer))
        return false;
    // Single-writer fields: the producer owns published and the drop counters, the writer
    // owns consumed and recycles state, and only thread exit, registration and stop (all
    // outside the logging call) touch state or owner from the producer's side.
    if (writes(producer, ^^lease::consumed) || writes(producer, ^^lease::state) || writes(producer, ^^lease::owner))
        return false;
    if (writes(writer, ^^lease::published) || writes(writer, ^^lease::full) || writes(writer, ^^lease::oversized))
        return false;
    auto handover = [](const effect &e) {
        for (auto step : e.steps())
            if (step.kind == step_kind::member &&
                (step.member == ^^lease::published || step.member == ^^lease::consumed ||
                 step.member == ^^lease::full || step.member == ^^lease::oversized))
                return true;
        return false;
    };
    auto on_lease = [](const effect &e) { return e.root == root_kind::region && e.entity == ^^lease_storage; };
    auto session_field = [](const effect &e) {
        if (e.root != root_kind::region || e.entity != ^^session_storage)
            return false;
        for (auto step : e.steps())
            if (step.kind == step_kind::deref || step.kind == step_kind::rest)
                return false;
        return true;
    };
    auto producer_state = [](const effect &e) {
        return e.root == root_kind::static_storage &&
               (e.entity == ^^tickets || e.entity == ^^ticket_slot || e.entity == ^^config);
    };
    for (const auto &e : writer)
        if (producer_state(e))
            return false;
    bool shared = false;
    for (auto [a, b] : conflict_witnesses(producer, writer)) {
        if ((on_lease(a) && !handover(a)) || (on_lease(b) && !handover(b)) || session_field(a) || session_field(b))
            return false;
        shared = shared || (on_lease(a) && on_lease(b));
    }
    return shared;
}
[[=std::meta::effects::at_end]] static_assert(only_cursor_conflicts(),
                                               "producer and writer must share only cursors and drop counters");

// The control thread writes the request and its targets, the worker only the acknowledgement.
// request/ack order the handover. Payload rings are only read on both sides.
void control_side(session &s) noexcept {
    (void)s.post(session::control::flush);
    (void)s.ack.load(acquire);
}
void worker_side(session &s) noexcept {
    const auto seq = s.request.load(acquire);
    if (s.due())
        s.acknowledge(seq);
}
[[=std::meta::effects::at_end]] static_assert(hoshino::shared_access(^^control_side, ^^worker_side,
                                     {^^session::request, ^^session::ack, ^^session::requested, ^^session::targets},
                                     {^^session::request, ^^session::requested, ^^session::targets}, {^^session::ack},
                                     {^^session::targets, ^^session::rings}));

}

void batch_emitter::operator()(output &) const noexcept {
    owner->emit();
}

session::session(const options &o, std::uint64_t generation) noexcept
    : count(o.producer_slots), capacity(o.ring_bytes), drain_quota(o.drain_quota),
      idle_ms(static_cast<std::uint32_t>(o.idle_wait.count())), epoch(generation),
      rings(count), scratch(capacity), targets(count), occupied((count + 63) / 64), words((count + 63) / 64),
      timer(hoshino::clock::make_timer()) {
    if (!rings)
        return;
    mirrored = map_rings({rings.get(), count}, capacity);
    if (!mirrored) {
        for (std::size_t i = 0; i < count; ++i) {
            rings[i].first_view.reset();
            rings[i].second_view.reset();
        }
        // VirtualAlloc returns zeroed pages; checked split copies handle the wrap.
        arena.reset(doro::detail::allocate(count * capacity));
        if (arena) {
            hoshino::win32::prefault(arena.get(), count * capacity);
            for (std::size_t i = 0; i < count; ++i)
                rings[i].bytes = arena.get() + i * capacity;
        }
    }
}

void session::idle_wait(std::uint32_t seq) noexcept {
    if (!idle_ms) {
        hoshino::win32::pause();
        return;
    }
    parked.store(true, release);
    if (request.load(acquire) == seq)
        doro::detail::wait_event(wake.get(), timer.get(), idle_ms);
    parked.store(false, release);
}
void session::failed(std::error_code code) noexcept {
    if (!first_error)
        first_error = code;
    errors.fetch_add(1, relaxed);
}
void session::emit() noexcept {
    if (!out.used)
        return;
    // A console converts each batch to UTF-16. Carry an incomplete UTF-8 character over a
    // batch boundary so that every sink receives complete sequences.
    std::size_t n = out.used;
    if (console && n == out.capacity) {
        std::size_t lead = n - 1;
        while (lead && n - lead < 4 && (static_cast<unsigned char>(out.data[lead]) & 0xc0) == 0x80)
            --lead;
        auto c = static_cast<unsigned char>(out.data[lead]);
        const unsigned width = match (c) -> unsigned {
            case 0xf0 ... 0xf4 => 4u;
            case 0xe0 ... 0xef => 3u;
            case 0xc2 ... 0xdf => 2u;
            case _ => 1u;
        };
        if (width > n - lead)
            n = lead;
    }
    bool healthy = true;
    for (auto &s : sinks) {
        if (s.failed) {
            healthy = false;
            continue;
        }
        // A sink does file or console I/O on its own object, never on the producers' leases.
        [[=std::meta::effects::accounted{std::meta::effects::performs{
            std::meta::effect_class::io | std::meta::effect_class::blocking | std::meta::effect_class::fence}}]]
        const result r = s.ref.write({out.data, n});
        if (!r) {
            s.failed = true;
            healthy = false;
            failed(r.error());
        }
    }
    if (healthy)
        written.fetch_add(pending_lines, relaxed);
    pending_lines = 0;
    out.used -= n;
    if (out.used)
        std::memmove(out.data, out.data + n, out.used);
}
void session::flush_sinks() noexcept {
    emit();
    for (auto &s : sinks) {
        if (s.failed)
            continue;
        [[=std::meta::effects::accounted{std::meta::effects::performs{
            std::meta::effect_class::io | std::meta::effect_class::blocking | std::meta::effect_class::fence}}]]
        const result r = s.ref.flush();
        if (!r) {
            s.failed = true;
            failed(r.error());
        }
    }
}
namespace {
// The site range markers. The linker sorts .doro$a < .doro$s$<symbol> < .doro$z.
[[gnu::section(".doro$a"), gnu::used]] constinit const char sites_begin{};
[[gnu::section(".doro$z"), gnu::used]] constinit const char sites_end{};
// A header's descriptor: the one in the site range whose address agrees in the low 23 bits.
const site &site_from(header h) noexcept {
    const auto begin = reinterpret_cast<std::uintptr_t>(&sites_begin);
    return *reinterpret_cast<const site *>(begin + ((h.bits - begin) & site_mask));
}
struct record_info {
    header h;
    const site *where;
    std::size_t overhead, payload;
};
void copy_out(const ring &q, std::uint64_t pos, void *dst, std::size_t n) noexcept {
    const auto off = pos & q.mask;
    const auto first = std::min(n, q.mask + 1 - off);
    std::memcpy(dst, q.bytes + off, first);
    if (n != first)
        std::memcpy(static_cast<std::byte *>(dst) + first, q.bytes, n - first);
}
record_info inspect(const ring &q, std::uint64_t pos) noexcept {
    record_info r;
    copy_out(q, pos, &r.h, sizeof(header));
    r.where = &site_from(r.h);
    r.overhead = sizeof(header);
    r.payload = r.where->fixed_payload;
    if (r.payload == dynamic_size) {
        copy_out(q, pos + r.overhead, &r.payload, sizeof(r.payload));
        r.overhead += sizeof(r.payload);
    }
    return r;
}
constexpr std::uint64_t record_bytes(const record_info &r) noexcept {
    return (r.overhead + r.payload + 7) & ~std::size_t{7};
}
}
statistics session::snapshot() const noexcept {
    statistics s;
    s.accepted = processed;
    for (std::size_t i = 0; i < count; ++i) {
        const auto &q = rings[i];
        auto pos = q.rendered;
        const auto end = published_end(*q.control);
        // Only the writer calls snapshot while running. Unconsumed bytes remain owned by it.
        while (pos != end) {
            pos += record_bytes(inspect(q, pos));
            ++s.accepted;
        }
        auto [full, large] = drop_counts(*q.control);
        s.queue_full += full;
        s.oversized += large;
    }
    s.no_slot = no_slot.load(relaxed);
    s.written = written.load(relaxed);
    s.output_errors = errors.load(relaxed);
    return s;
}
void session::report_losses() noexcept {
    statistics s;
    for (std::size_t i = 0; i < count; ++i) {
        auto [full, large] = drop_counts(*rings[i].control);
        s.queue_full += full;
        s.oversized += large;
    }
    s.no_slot = no_slot.load(relaxed);
    if (s.queue_full == reported_full && s.oversized == reported_large && s.no_slot == reported_slots)
        return;
    out.append("doro dropped full=");
    render_leaf(out, s.queue_full - reported_full);
    out.append(" oversized=");
    render_leaf(out, s.oversized - reported_large);
    out.append(" no_slot=");
    render_leaf(out, s.no_slot - reported_slots);
    out.character('\n');
    reported_full = s.queue_full;
    reported_large = s.oversized;
    reported_slots = s.no_slot;
}
bool sites_addressable() noexcept {
    const auto begin = reinterpret_cast<std::uintptr_t>(&sites_begin);
    return reinterpret_cast<std::uintptr_t>(&sites_end) - begin <= site_mask;
}
void session::line(header h, const site &where, ring &q, reader &in) noexcept {
    const auto &severity = level_table[std::to_underlying(where.severity)];
    const auto raw = match (h) -> std::uint64_t {
        case {.tsc: auto bits} => rebase_stamp(now_tsc, bits);
        case {.qpc: auto bits} => do {
            if (!now_qpc)
                now_qpc = static_cast<std::uint64_t>(hoshino::clock::qpc());
            do_return rebase_stamp(now_qpc, bits) | qpc_tag;
        };
    };
    auto us = q.last_us = std::max(q.last_us, clock.micros(raw));
    out.character('+');
    render_leaf(out, us / 1000);
    auto fraction = us % 1000;
    const char decimal[]{'.',
                         static_cast<char>('0' + fraction / 100),
                         static_cast<char>('0' + fraction / 10 % 10),
                         static_cast<char>('0' + fraction % 10),
                         'm',
                         's',
                         ' '};
    out.append({decimal, sizeof(decimal)});
    out.append(severity.display);
    out.append(" [t");
    out.append({q.thread_text, q.thread_length});
    out.append("] ");
    if (severity.location) {
        out.append(where.file);
        out.character(':');
        render_leaf(out, where.line);
        out.character(' ');
    }
    // A site's generated renderer reads its record and appends to `out`, which may hand a full
    // batch to the sinks. It never sees a lease.
    [[=std::meta::effects::accounted{
        std::meta::effects::performs{std::meta::effect_class::io | std::meta::effect_class::blocking |
                                     std::meta::effect_class::fence} +
        std::meta::effects::reads_param{0} + std::meta::effects::writes_param{0} +
        std::meta::effects::reads_param{1} + std::meta::effects::writes_param{1}}]]
    const bool rendered = where.render(out, in);
    if (!rendered) {
        out.append(" [doro format error]");
        failed(std::make_error_code(std::errc::invalid_argument));
    }
    out.character('\n');
    ++pending_lines;
    ++processed;
}
bool session::drain(ring &q) noexcept {
    auto &lane = *q.control;
    auto pos = q.rendered;
    const auto end = published_end(lane);
    if (pos == end)
        return false;
    // Every record below was stamped before this point: the clock reading headers rebase around.
    now_tsc = __builtin_ia32_rdtsc();
    now_qpc = 0;
    if (end - pos >= capacity / 4) {
        // Freeze a whole-record batch before giving its queue bytes back to the producer.
        auto batch_end = pos;
        for (std::size_t i = 0; batch_end != end && i < drain_quota; ++i)
            batch_end += record_bytes(inspect(q, batch_end));
        copy_out(q, pos, scratch.get(), batch_end - pos);
        release_bytes(lane, batch_end);
        hoshino::byte_reader<> batch{std::span<const std::byte>(scratch.get(), std::size_t(batch_end - pos))};
        while (pos != batch_end) {
            const auto first = batch.position();
            const auto h = batch.take<header>().value_or(header{});
            const auto &where = site_from(h);
            auto n = where.fixed_payload;
            if (n == dynamic_size)
                n = batch.take<std::size_t>().value_or(0);
            reader in{batch.rest().first(std::min(n, batch.remaining()))};
            // Records are 8-byte aligned in the queue; a corrupt length ends the batch.
            if (!batch.seek(first + ((batch.position() - first + n + 7) & ~std::size_t{7}))) {
                pos = batch_end;
                break;
            }
            line(h, where, q, in);
            pos = q.rendered + static_cast<std::uint64_t>(batch.position());
        }
    } else {
        for (std::size_t i = 0; pos != end && i < drain_quota; ++i) {
            auto r = inspect(q, pos);
            auto start = pos + r.overhead, off = start & q.mask;
            auto *bytes = q.bytes + off;
            if (r.payload > capacity - off) {
                copy_out(q, start, scratch.get(), r.payload);
                bytes = scratch.get();
            }
            reader in{std::span<const std::byte>(bytes, r.payload)};
            line(r.h, *r.where, q, in);
            pos += record_bytes(r);
        }
        release_bytes(lane, pos);
    }
    q.rendered = pos;
    return true;
}
void session::recycle(std::uint64_t &seen, bool &pending) noexcept {
    // The worker avoids touching active producers' lease cache lines between thread exits.
    auto notices = retirements.load(acquire);
    if (notices == seen && !pending)
        return;
    seen = notices;
    pending = false;
    for (std::size_t i = 0; i < count; ++i) {
        auto &q = rings[i];
        match (slot_state{slot_word(*q.control)}) {
            case {.retired: auto generation} if (generation == epoch) => {
                if (published_end(*q.control) != q.rendered)
                    pending = true;
                else {
                    occupied[i / 64].fetch_and(~(std::uint64_t{1} << (i % 64)), relaxed);
                    recycle_slot(*q.control, epoch);
                }
            }
            case _ => {}
        };
    }
}
void session::run() noexcept {
    std::uint32_t completed = 0;
    std::uint64_t seen_retirements = 0;
    bool pending_retirement = false;
    for (;;) {
        bool busy = false;
        for (std::size_t w = 0; w < words; ++w) {
            auto word = (rotation / 64 + w) % words;
            auto bits = occupied[word].load(acquire);
            auto shift = static_cast<int>(rotation % 64);
            bits = std::rotr(bits, shift);
            while (bits) {
                auto bit = (std::countr_zero(bits) + shift) % 64;
                busy = drain(rings[word * 64 + bit]) || busy;
                bits &= bits - 1;
            }
        }
        ++rotation;
        if (clock.poll() && config.open_epoch.load(acquire)) {
            // Switch producers between domains. Stop closes the epoch with a plain store, so both
            // directions compare-exchange against the epoch this session opened.
            if (clock.mode == elapsed_clock::state::tsc) {
                config.tsc_enabled.store(true, release);
                config.linear_tsc.store(mirrored, release);
                auto open = epoch;
                if (mirrored)
                    config.open_epoch.compare_exchange_strong(open, epoch | 1, acq_rel);
            } else {
                auto open = epoch | 1;
                config.open_epoch.compare_exchange_strong(open, epoch, acq_rel);
                config.linear_tsc.store(false, release);
                config.tsc_enabled.store(false, release);
            }
        }
        auto seq = request.load(acquire);
        recycle(seen_retirements, pending_retirement);
        if (seq != completed) {
            if (due()) {
                bool leave = false;
                match (requested) {
                    case control::sample => { measured = snapshot(); }
                    case control::flush => {
                        report_losses();
                        flush_sinks();
                    }
                    case control::stop => {
                        report_losses();
                        flush_sinks();
                        leave = true;
                    }
                };
                completed = seq;
                acknowledge(seq);
                if (leave)
                    return;
            }
        }
        // A request can arrive after the scan observed empty rings. Recheck its targets before parking.
        if (!busy && seq == completed) {
            report_losses();
            emit();
            idle_wait(seq);
        }
    }
}
std::uint32_t session::post(control what) noexcept {
    if (what != control::sample)
        for (std::size_t i = 0; i < count; ++i)
            targets[i] = published_end(*rings[i].control);
    requested = what;
    return request.fetch_add(1, release) + 1;
}
bool session::due() const noexcept {
    if (requested == control::sample)
        return true;
    for (std::size_t i = 0; i < count; ++i)
        if (rings[i].rendered < targets[i])
            return false;
    return true;
}
void session::acknowledge(std::uint32_t seq) noexcept {
    ack.store(seq, release);
    hoshino::win32::wake_one(&ack);
}
result session::barrier(control what) noexcept {
    auto seq = post(what);
    hoshino::win32::signal(wake.get());
    for (;;) {
        auto old = ack.load(acquire);
        if (old == seq)
            break;
        hoshino::win32::wait_on_address(&ack, &old, sizeof(old), hoshino::win32::infinite);
    }
    if (first_error)
        return std::unexpected(first_error);
    return {};
}
}
