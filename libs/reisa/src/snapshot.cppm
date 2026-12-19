// Reserve every committed byte before writing a snapshot.
export module reisa:snapshot;
import std;
import hoshino;
import :core;
import :trace;

export namespace reisa {
using hoshino::hash128;
using hoshino::lane_hash;
using hoshino::lane_hasher;
using hoshino::state_hash128;
}

namespace reisa::detail {
template <class T>
concept state_item = std::is_trivially_copyable_v<T>;

// Item classes a world reports while visiting its state: `state` is hashed and saved, `local`
// only saved (layout that depends on this process's history), `hash_only` only hashed.
enum class item : std::uint8_t { state, local, hash_only };
inline constexpr bool hashed(item k) noexcept { return k != item::local; }
inline constexpr bool saved(item k) noexcept { return k != item::hash_only; }

template <class Sink> struct state_visitor {
    static constexpr bool restoring = Sink::restoring;
    using ptr = std::conditional_t<restoring, void *, const void *>;
    Sink sink;
    bool failed = false;

    inline void take(item k, ptr p, std::size_t n) noexcept {
        if (!failed && !sink.take(k, p, n)) failed = true;
    }
    // T is const in reading passes; a restoring pass needs it mutable.
    template <class T> requires state_item<std::remove_const_t<T>>
    inline void state(T &v) noexcept { take(item::state, &v, sizeof(T)); }
    template <class T> requires state_item<std::remove_const_t<T>>
    inline void local(T &v) noexcept { take(item::local, &v, sizeof(T)); }
    template <class T> requires state_item<std::remove_const_t<T>>
    inline void state_span(T *p, std::size_t n) noexcept { take(item::state, p, n * sizeof(T)); }
    template <class T> requires state_item<std::remove_const_t<T>>
    inline void local_span(T *p, std::size_t n) noexcept { take(item::local, p, n * sizeof(T)); }
    template <state_item T> inline void hash_only(const T *p, std::size_t n) noexcept {
        if constexpr (!restoring) take(item::hash_only, p, n * sizeof(T));
    }
    template <class S> inline void state_array(S &s, std::size_t n) noexcept { array(item::state, s, n); }
    template <class S> inline void local_array(S &s, std::size_t n) noexcept { array(item::local, s, n); }
    inline void fail() noexcept { failed = true; }

private:
    template <class S> inline void array(item k, S &s, std::size_t n) noexcept {
        using T = std::remove_cvref_t<decltype(*s.data())>;
        if constexpr (restoring) {
            if (failed || !sink.fits(n, sizeof(T)) || !s.ensure(n)) {
                failed = true;
                return;
            }
        }
        take(k, s.data(), n * sizeof(T));
    }
};

struct size_sink {
    static constexpr bool restoring = false;
    std::size_t hashed = 0, saved = 0;
    inline bool take(item k, const void *, std::size_t n) noexcept {
        if (detail::hashed(k)) hashed += n;
        if (detail::saved(k)) saved += n;
        return true;
    }
};
// Feeds the hashed items to a lane_hasher.
template <class Stream> struct hash_sink {
    static constexpr bool restoring = false;
    Stream &h;
    inline bool take(item k, const void *p, std::size_t n) noexcept {
        if (hashed(k)) h.feed(p, n);
        return true;
    }
};
// Copies the hashed (the stream world_hash hashes; tests) or the saved items out.
template <bool Hashed> struct copy_out {
    static constexpr bool restoring = false;
    std::span<std::byte> out;
    std::size_t at = 0;
    inline bool take(item k, const void *p, std::size_t n) noexcept {
        if (Hashed ? !hashed(k) : !saved(k)) return true;
        if (n > out.size() - at) return false;
        if (n != 0) std::memcpy(out.data() + at, p, n);
        at += n;
        return true;
    }
};
struct copy_in {
    static constexpr bool restoring = true;
    std::span<const std::byte> in;
    std::size_t at = 0;
    inline bool fits(std::size_t n, std::size_t size) const noexcept { return n <= (in.size() - at) / size; }
    inline bool take(item k, void *p, std::size_t n) noexcept {
        if (!saved(k)) return true;
        if (n > in.size() - at) return false;
        if (n != 0) std::memcpy(p, in.data() + at, n);
        at += n;
        return true;
    }
};

// One current rollback layout: restore accepts only this revision.
inline constexpr std::uint16_t snapshot_version = 3;
using snapshot_frame = hoshino::envelope<0x504E5352u, snapshot_version, false>; // "RSNP"

}

export namespace reisa {
// Hashed bytes of w's state (the length of the stream world_hash hashes).
template <class W> inline std::size_t hashed_size(const W &w) noexcept {
    detail::state_visitor<detail::size_sink> s;
    w.visit_state(s);
    return s.sink.hashed;
}
// Bytes save_state writes for w now (header included).
template <class W> inline std::size_t state_size(const W &w) noexcept {
    detail::state_visitor<detail::size_sink> s;
    w.visit_state(s);
    return detail::snapshot_frame::size_for(s.sink.saved);
}

// The digest of w's deterministic state (see the header comment); equal on every machine that
// ran the same simulation.
template <class W, class Stream> inline void feed_hashed_state(const W &w, Stream &h) noexcept {
    detail::state_visitor<detail::hash_sink<Stream>> v{{h}};
    w.visit_state(v);
}
template <class W> inline hash128 world_hash(const W &w, std::uint64_t seed = 0) noexcept {
    lane_hasher h(seed, hashed_size(w));
    feed_hashed_state(w, h);
    return h.finish();
}

// The hashed stream itself (tests and tools): world_hash(w, seed) == lane_hash(stream, seed).
template <class W> inline result<std::size_t> write_hashed_stream(const W &w, std::span<std::byte> out) noexcept {
    detail::state_visitor<detail::copy_out<true>> v{{out}};
    w.visit_state(v);
    if (v.failed)
        return std::unexpected(error::capacity_exhausted);
    return v.sink.at;
}

template <class W> inline result<std::size_t> save_state(const W &w, std::span<std::byte> out) noexcept {
    using frame = detail::snapshot_frame;
    if (out.size() < frame::overhead)
        return std::unexpected(error::capacity_exhausted);
    const auto payload = frame::payload_of(out);
    detail::state_visitor<detail::copy_out<false>> v{{payload}};
    w.visit_state(v);
    if (v.failed)
        return std::unexpected(error::capacity_exhausted);
    frame::seal(out.first(frame::size_for(v.sink.at)));
    return frame::size_for(v.sink.at);
}

template <class W> inline result<void> restore_state(W &w, std::span<const std::byte> in) noexcept pre(!w.iterating()) {
    auto refuse = [&] {
        if (w.trace())
            w.trace().on_trace({.kind = trace_kind::restore_failed, .value = static_cast<std::uint64_t>(error::malformed_delta)});
        return std::unexpected(error::malformed_delta);
    };
    const auto opened = detail::snapshot_frame::open(in);
    if (!opened || opened->version != detail::snapshot_version)
        return refuse();
    detail::state_visitor<detail::copy_in> v{{opened->payload}};
    w.visit_state(v);
    if (v.failed || v.sink.at != v.sink.in.size())
        return refuse();
    return {};
}

// Largest delta encode_delta can write for these sizes.
constexpr std::size_t max_delta_bytes(std::size_t base_size, std::size_t target_size) noexcept {
    return hoshino::delta::block_bound(base_size, target_size);
}

// XOR delta from `base` to `target`: the 64-byte blocks that differ (bytes past an image's end
// count as zero). Returns the delta's size.
inline result<std::size_t> encode_delta(std::span<const std::byte> base, std::span<const std::byte> target,
                                        std::span<std::byte> out) noexcept {
    return hoshino::delta::block_encode(base, target, out) ?? [](hoshino::delta::failure f) noexcept {
        return f == hoshino::delta::failure::too_large ? error::invalid_argument : error::capacity_exhausted;
    };
}

// Turns `image` (its first base_size bytes) into the delta's target in place; returns the target
// size. Every block index is checked against the target size and image.size() before any write.
inline result<std::size_t> apply_delta(std::span<std::byte> image, std::size_t base_size,
                                       std::span<const std::byte> delta) noexcept {
    return hoshino::delta::block_apply(image, base_size, delta)
        ?? [](hoshino::delta::failure) noexcept { return error::malformed_delta; };
}

struct rollback_options {
    std::uint32_t slots = 32;                      // ticks of history (sunna's default window)
    std::size_t bytes_per_slot = std::size_t{1} << 24;
};

class rollback_ring {
public:
    rollback_ring() = default;
    rollback_ring(rollback_ring &&) noexcept = default;
    rollback_ring &operator=(rollback_ring &&) noexcept = default;

    inline static result<rollback_ring> open(rollback_options o = {}) noexcept {
        if (o.slots == 0 || o.bytes_per_slot < 64 || o.bytes_per_slot > std::numeric_limits<std::size_t>::max() / o.slots - 63)
            return std::unexpected(error::invalid_argument);
        rollback_ring r;
        r.options_ = o;
        r.options_.bytes_per_slot = (o.bytes_per_slot + 63) / 64 * 64;
        r.bytes_ = reservation::open(std::size_t{o.slots} * r.options_.bytes_per_slot)??;
        r.ticks_ = make_array<std::uint64_t>(o.slots)??;
        r.sizes_ = make_array<std::size_t>(o.slots)??;
        for (std::uint32_t k = 0; k < o.slots; ++k)
            r.ticks_[k] = ~std::uint64_t{0};
        return r;
    }

    template <class W> inline result<void> save(const W &w, std::uint64_t tick) noexcept {
        const std::uint32_t k = static_cast<std::uint32_t>(tick % options_.slots);
        bytes_.ensure(std::size_t{k + 1} * options_.bytes_per_slot)??;
        auto n = save_state(w, std::span{slot(k), options_.bytes_per_slot})??;
        ticks_[k] = tick;
        sizes_[k] = n;
        return {};
    }

    template <class W> inline result<void> restore(W &w, std::uint64_t tick) noexcept {
        const auto bytes = saved(tick);
        if (bytes.empty())
            return std::unexpected(error::invalid_argument);
        const std::span<const std::byte> ranges[1]{bytes};
        hoshino::memory::prefetch(ranges);
        return restore_state(w, bytes);
    }

    inline bool has(std::uint64_t tick) const noexcept { return ticks_ && ticks_[tick % options_.slots] == tick; }
    // The saved bytes of `tick`, or empty if that tick is not in the window.
    inline std::span<const std::byte> saved(std::uint64_t tick) const noexcept {
        if (!has(tick))
            return {};
        const std::uint32_t k = static_cast<std::uint32_t>(tick % options_.slots);
        return {slot(k), sizes_[k]};
    }

private:
    inline std::byte *slot(std::uint32_t k) const noexcept { return bytes_.data() + std::size_t{k} * options_.bytes_per_slot; }

    rollback_options options_{};
    reservation bytes_;
    startup_array<std::uint64_t> ticks_;
    startup_array<std::size_t> sizes_;
};
}
