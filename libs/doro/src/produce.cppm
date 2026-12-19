export module doro:produce;
import std;
import hoshino;
import :api;
import :wire;

namespace doro::detail {
using std::meta::effect_class;
namespace effects = std::meta::effects;
// What no logging call may do, proven for every instantiation (doro:macros): it is hot.
inline constexpr auto producer_forbidden = hoshino::hot_effects;
inline constexpr auto relaxed = std::memory_order_relaxed, acquire = std::memory_order_acquire,
                      release = std::memory_order_release, acq_rel = std::memory_order_acq_rel,
                      seq_cst = std::memory_order_seq_cst;

// Slot state: a generation (multiple of 8) plus a mode in the low three bits, in one word.
// std::alternative_traits lets `match` destructure it into a mode and its generation.
enum class slot_mode : std::uint64_t { free_slot, idle, retired, closed };
inline constexpr std::uint64_t mode_mask = 7;
struct slot_state {
    std::uint64_t word;
    constexpr std::uint64_t generation() const noexcept {
        return word & ~mode_mask;
    }
    static constexpr std::uint64_t make(std::uint64_t generation, slot_mode m) noexcept {
        return (generation & ~mode_mask) | std::to_underlying(m);
    }
};
// The legal transitions. A rule exists only for the modes it may leave; writer.cpp proves the
// table is total over its events, closes the recycle cycle and keeps `closed` absorbing.
template <slot_mode M>
    requires(M == slot_mode::free_slot)
constexpr slot_mode on_claim() noexcept {
    return slot_mode::idle;
}
template <slot_mode M>
    requires(M == slot_mode::idle)
constexpr slot_mode on_retire() noexcept {
    return slot_mode::retired;
}
template <slot_mode M>
    requires(M == slot_mode::retired)
constexpr slot_mode on_recycle() noexcept {
    return slot_mode::free_slot;
}
template <slot_mode M>
    requires(M != slot_mode::closed)
constexpr slot_mode on_close() noexcept {
    return slot_mode::closed;
}
template <slot_mode M> constexpr slot_mode on_open() noexcept {
    return slot_mode::free_slot;
}
}

template <> struct std::alternative_traits<doro::detail::slot_state> {
    static constexpr std::alternative_info alternatives[]{^^unsigned long long, ^^unsigned long long,
                                                          ^^unsigned long long, ^^unsigned long long};
    static constexpr bool has_residual_states = false;
    static constexpr doro::detail::slot_mode index(const doro::detail::slot_state &s) noexcept {
        return static_cast<doro::detail::slot_mode>(s.word & doro::detail::mode_mask);
    }
    template <doro::detail::slot_mode, class Self> static constexpr std::uint64_t get(Self &&self) noexcept {
        return self.generation();
    }
};

namespace doro::detail {
struct ring_bytes;
struct lease_storage;
struct ticket;
struct alignas(64) lease {
    std::atomic<std::uint64_t> state{slot_state::make(0, slot_mode::closed)};
    [[=effects::region{^^ring_bytes}]] std::byte *bytes{};
    std::size_t mask{};
    alignas(64) std::atomic<std::uint64_t> published{};
    alignas(64) std::atomic<std::uint64_t> consumed{};
    alignas(64) std::atomic<std::uint64_t> full{}, oversized{};
    std::atomic<ticket *> owner{};
};
struct alignas(64) ticket {
    [[=effects::region{^^lease_storage}]] lease *control{};
    std::uint64_t fast_epoch{1};      // Session generation with the mapped-TSC bit set.
    std::atomic<std::uint64_t> position{};   // Bit zero pins this TLS owner during publication.
    [[=effects::region{^^ring_bytes}]] std::byte *bytes{};
    std::size_t mask{};
    std::uint64_t limit{};
};
static_assert(sizeof(ticket) == 64);
static_assert(sizeof(lease) == 5 * 64); // state line, two cursor lines, one line per drop counter
// The TEB slot at gs:0x1480 holds a ticket index. Zero is the shared unattached sentinel.
inline constexpr std::size_t ticket_limit = 65536;
extern constinit ticket tickets[ticket_limit + 1];
// The TlsAlloc index, below 64 so it lies in the TEB's inline slots. The first start() sets it
// before any severity is enabled, and it never changes after that.
extern constinit std::uint32_t ticket_slot;
struct alignas(64) configuration {
    std::atomic<unsigned char> threshold{std::to_underlying(level::off)};
    std::atomic<bool> tsc_enabled{}, linear_tsc{};
    std::atomic<std::uint64_t> open_epoch{};
};
extern constinit configuration config;
inline constexpr auto qpc_tag = std::uint64_t{1} << 63;

[[=effects::performs{effect_class::nondeterministic}]] std::uint64_t qpc_stamp() noexcept;
// Attaches a ticket to the calling thread if it has none, claims a ring slot for it and
// returns the ticket's index, or 0 on failure. Never allocates or blocks.
[[gnu::cold]] [[=effects::trusted, =effects::performs{effect_class::fence}]] std::uint32_t register_producer() noexcept;
// Wakes a parked writer: one SetEvent, never blocking.
[[gnu::cold]] [[=effects::trusted, =effects::performs{effect_class::none}]] void notify_backlog() noexcept;

[[gnu::always_inline]] inline bool enabled(level l) noexcept {
    return std::to_underlying(l) >= config.threshold.load(relaxed);
}
// Reading thread-local OS state is nondeterministic.
consteval { effects::model(^^__readgsqword, effects::performs{effect_class::nondeterministic}); }
[[gnu::always_inline]] inline std::size_t ticket_index() noexcept {
    return __readgsqword(0x1480ul + 8ul * ticket_slot);
}
// Keeps the ticket address in a register across encoding and publication. The empty asm is
// invisible to the effect analysis, so the bound says it returns its argument untouched.
[[gnu::always_inline]] [[=effects::trusted]] inline ticket *pin([[=effects::returned]] ticket *cursor) noexcept {
    asm("" : "+r"(cursor));
    return cursor;
}
[[gnu::always_inline]] inline void prefetch_write(const void *p) noexcept {
    __builtin_prefetch(p, 1, 3);
}
[[gnu::always_inline]] inline ticket &producer_cursor() noexcept {
    return *pin(&tickets[ticket_index()]);
}
[[gnu::always_inline]] inline std::uint64_t enter(ticket &cursor, std::uint64_t &pos) noexcept {
    pos = cursor.position.load(relaxed);
    cursor.position.store(pos | 1, relaxed);
    // Shutdown uses the process-wide write barrier before inspecting this unique TLS owner.
    std::atomic_signal_fence(std::memory_order_seq_cst);
    return config.open_epoch.load(acquire);
}
// Unpins the entered ticket and registers, which may move the thread from the sentinel to its
// own ticket; `cursor` follows the move.
[[gnu::cold]] inline lease *finish_admission(ticket *&cursor, std::uint64_t state, std::uint64_t &pos) noexcept {
    if (state && (state | 1) == cursor->fast_epoch)
        return cursor->control;
    // The sentinel is shared by every unattached thread and owns no lease: leave its line alone.
    if (cursor != &tickets[0])
        cursor->position.store(pos, release);
    const auto index = register_producer();
    if (!index)
        return nullptr;
    cursor = &tickets[index];
    pos = cursor->position.load(relaxed) & ~std::uint64_t{1};
    return cursor->control;
}
inline void count(std::atomic<std::uint64_t> &counter) noexcept {
    counter.store(counter.load(relaxed) + 1, relaxed);
}
[[gnu::always_inline]] inline void leave(ticket &cursor, std::uint64_t pos) noexcept {
    cursor.position.store(pos, release);
}
// The stamp field of a record header (see header in doro:wire).
[[gnu::always_inline]] inline std::uint64_t tsc_stamp() noexcept {
    return __builtin_ia32_rdtsc() << stamp_shift;
}
inline std::uint64_t timestamp() noexcept {
    return config.tsc_enabled.load(relaxed) ? tsc_stamp() : qpc_stamp();
}

struct contiguous {
    std::byte *pos;
    [[gnu::always_inline]] inline void put(const void *src, std::size_t n) noexcept {
        hoshino::copy_bytes_avx512(pos, static_cast<const std::byte *>(src), n);
        pos += n;
    }
};
struct wrapping {
    std::byte *data;
    std::size_t mask;
    std::uint64_t pos;
    // Members defined in a module interface are not implicitly inline; without inline an
    // importer sees no body and the effect analysis reports an opaque call.
    inline void put(const void *src, std::size_t n) noexcept {
        if (!n)
            return;
        auto off = pos & mask;
        auto first = std::min(n, mask + 1 - off);
        std::memcpy(data + off, src, first);
        if (n != first)
            std::memcpy(data, static_cast<const std::byte *>(src) + first, n - first);
        pos += n;
    }
};
template <class Writer, class T> [[gnu::always_inline]] inline void put_scalar(Writer &out, const T &value) noexcept {
    if constexpr (std::same_as<Writer, contiguous>) {
        std::memcpy(out.pos, std::addressof(value), sizeof(T));
        out.pos += sizeof(T);
    } else
        out.put(std::addressof(value), sizeof(T));
}
[[gnu::always_inline]] inline void commit(ticket &cursor, lease &lane, std::uint64_t previous,
                                          std::uint64_t end) noexcept {
    lane.published.store(end, release);
    constexpr auto wake_bytes = std::uint64_t{16384};
    if (((previous ^ end) & ~(wake_bytes - 1)) != 0 && end - lane.consumed.load(acquire) >= wake_bytes)
        [[unlikely]]
        notify_backlog();
    leave(cursor, end);
}
template <bool Dynamic, class Writer>
[[gnu::always_inline]] inline void prefix(Writer &w, const site *where, std::size_t payload,
                                          std::uint64_t stamp) noexcept {
    put_scalar(w, header{stamp | (reinterpret_cast<std::uintptr_t>(where) & site_mask)});
    if constexpr (Dynamic)
        put_scalar(w, payload);
}
template <bool Dynamic, class Encode>
[[gnu::cold, gnu::noinline]] void encode_fallback(ticket &cursor, const site *where, std::size_t payload,
                                                  const Encode &encode, std::uint64_t pos) noexcept {
    constexpr auto overhead = sizeof(header) + (Dynamic ? sizeof(std::size_t) : 0);
    const auto off = pos & cursor.mask;
    const auto tick = timestamp();
    if (payload + overhead <= cursor.mask + 1 - off) {
        contiguous bytes{cursor.bytes + off};
        prefix<Dynamic>(bytes, where, payload, tick);
        encode(bytes);
    } else {
        wrapping bytes{cursor.bytes, cursor.mask, pos};
        prefix<Dynamic>(bytes, where, payload, tick);
        encode(bytes);
    }
}
template <bool Fast, bool Dynamic, class Encode>
[[gnu::always_inline]] inline void publish(ticket &cursor, lease *lane, std::uint64_t pos, const site *where,
                                           std::size_t payload, const Encode &encode) noexcept {
    prefetch_write(&lane->published);
    constexpr auto overhead = sizeof(header) + (Dynamic ? sizeof(std::size_t) : 0);
    auto size = (payload + overhead + 7) & ~std::size_t{7};
    if (cursor.limit - pos < size || (Dynamic && payload > dynamic_size - overhead - 7)) [[unlikely]] {
        if (payload > cursor.mask + 1 - overhead) {
            count(lane->oversized);
            leave(cursor, pos);
            return;
        }
        cursor.limit = lane->consumed.load(acquire) + cursor.mask + 1;
        if (cursor.limit - pos < size) {
            count(lane->full);
            leave(cursor, pos);
            return;
        }
    }
    auto off = pos & cursor.mask;
    auto *base = cursor.bytes;
    prefetch_write(base + ((pos + 192) & cursor.mask));
    if constexpr (Fast) {
        contiguous bytes{base + off};
        prefix<Dynamic>(bytes, where, payload, tsc_stamp());
        encode(bytes);
    } else
        encode_fallback<Dynamic>(cursor, where, payload, encode, pos);
    commit(cursor, *lane, pos, pos + size);
}
template <bool Dynamic, class Encode>
[[gnu::cold, gnu::noinline]] void publish_fallback(ticket &entered, std::uint64_t state, std::uint64_t pos,
                                                   const site *where, std::size_t payload,
                                                   const Encode &encode) noexcept {
    auto *cursor = &entered;
    if (auto *lane = finish_admission(cursor, state, pos))
        publish<false, Dynamic>(*cursor, lane, pos, where, payload, encode);
}
template <bool Dynamic, class Encode>
[[gnu::always_inline]] inline void send(const site *where, std::size_t payload, const Encode &encode) noexcept {
    auto &cursor = producer_cursor();
    std::uint64_t pos;
    auto state = enter(cursor, pos);
    if (state == cursor.fast_epoch) [[likely]]
        publish<true, Dynamic>(cursor, cursor.control, pos, where, payload, encode);
    else
        publish_fallback<Dynamic>(cursor, state, pos, where, payload, encode);
}

struct measure {
    span_bytes *next;
    std::size_t bytes;
    template <class T> void string(const T &value) noexcept {
        auto ref = bytes_of(value);
        *next++ = ref;
        bytes += std::min(ref.size, dynamic_size - bytes);
    }
};
template <class Writer> struct pack {
    Writer &w;
    const span_bytes *next;
    template <class T> void string(const T &) noexcept {
        auto ref = *next++;
        put_scalar(w, ref.size);
        w.put(ref.data, ref.size);
    }
};
struct bounded_pack {
    wrapping w;
    std::size_t used{}, available;
    inline void put(const void *p, std::size_t n) noexcept {
        if (n <= available - std::min(available, used))
            w.put(p, n);
        used += std::min(n, dynamic_size - used);
    }
    template <class T> void string(const T &value) noexcept {
        auto ref = bytes_of(value);
        put(&ref.size, sizeof(ref.size));
        put(ref.data, ref.size);
    }
};
}
