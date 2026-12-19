export module reisa:events;
import std;
import hoshino;
import :core;

export namespace reisa {
template <class T> class event_stream {
    static_assert(std::is_trivially_copyable_v<T>, "reisa: events are trivially copyable");

public:
    using component_type = T;
    struct alignas(64) hot_header {
        std::uint32_t cursor = 0;    // next slot in the current buffer (may exceed capacity)
        std::uint32_t previous = 0;  // events in the previous buffer
        std::uint32_t capacity = 0;  // per buffer
        std::uint32_t current_base = 0; // 0 or capacity: which half is current
        std::uint32_t dropped = 0;   // pushes refused since open()
    };

    event_stream() = default;
    event_stream(event_stream &&) noexcept = default;
    event_stream &operator=(event_stream &&) noexcept = default;

    inline static result<event_stream> open(std::uint32_t capacity, std::uint32_t entities = 0) noexcept {
        if (!capacity || capacity == std::numeric_limits<std::uint32_t>::max())
            return std::unexpected(error::invalid_argument);
        event_stream s;
        s.hot_.capacity = capacity;
        // Commit sort scratch with both buffers. No OS calls during the first drain.
        const std::size_t slots = std::size_t{capacity} * 3;
        s.slots_ = slab<T>::open(slots, 1)??;
        s.slots_.ensure(slots)??;
        if constexpr (requires { typename T::indexed_targets; }) {
            if (!entities) return std::unexpected(error::invalid_argument);
            s.pending_ = slab<entity>::open(entities)??;
            s.pending_.ensure(entities)??;
        }
        return s;
    }

    // Lock-free; safe from several threads at once.
    inline result<void> push(const T &value) noexcept {
        if constexpr (requires { typename T::indexed_targets; })
            if (value.target.is_null() || value.target.index() >= pending_.capacity())
                return std::unexpected(error::invalid_argument);
        const std::uint32_t at = claim();
        if (at >= hot_.capacity) {
            std::atomic_ref<std::uint32_t>(hot_.dropped).fetch_add(1, std::memory_order_relaxed);
            return std::unexpected(error::queue_full);
        }
        slots_.data()[hot_.current_base + at] = value;
        return {};
    }

    // One writer per live entity, just like the associated component column. The
    // dense prefix is the fast path. Beyond it, one full handle per slot suffices
    // even if a decision is revised. All producers join before the drain.
    inline void mark_target(entity e) noexcept requires requires { typename T::indexed_targets; }
        pre(e.index() < pending_.capacity()) {
        const auto at = claim();
        if (at < hot_.capacity)
            slots_[hot_.current_base + at] = T{e};
        else
            pending_[e.index()] = e;
    }

    template <class Fn> inline result<void> drain_targets(Fn &&commit) noexcept
        requires requires { typename T::indexed_targets; }
    {
        if (!hot_.cursor) return {};
        sort_by_target()??;
        auto *dense = slots_.data() + hot_.current_base;
        if (hot_.cursor <= hot_.capacity) {
            // Sorted revisions are adjacent. Consume only after success so
            // retry can resume even if the failed handle was in slot zero.
            const auto n = hot_.cursor;
            for (std::uint32_t pos = 0; pos < n; ++pos) {
                const auto e = dense[pos].target;
                if (!e.is_null() && (pos + 1 == n || dense[pos + 1].target.index() != e.index()))
                    commit(e)??;
                dense[pos].target = entity{};
            }
            hot_.cursor = 0;
            return {};
        }
        const auto n = hot_.capacity;
        std::uint32_t pos = 0;
        // Stable sort preserves revisions by the single writer for each slot.
        // A successful commit consumes the record immediately, even on partial drains.
        auto consume = [&](std::size_t until) noexcept -> result<void> {
            while (pos < n && dense[pos].target.index() < until) {
                const entity e = dense[pos].target;
                if (!e.is_null() && (pos + 1 == n || dense[pos+1].target.index() != e.index()) &&
                    pending_[e.index()].is_null())
                    commit(e)??;
                dense[pos++].target = entity{};
            }
            return {};
        };
        for (auto &e : pending_.view(pending_.capacity())) {
            if (e.is_null()) continue;
            consume(std::size_t{e.index()} + 1)??;
            commit(e)??;
            e = entity{};
        }
        consume(pending_.capacity())??;
        hot_.cursor = 0; // the successful merge has already cleared pending_
        return {};
    }

    // Events of this frame and of the previous one.
    inline std::span<const T> current() const noexcept {
        return {slots_.data() + hot_.current_base, std::min(hot_.cursor, hot_.capacity)};
    }
    inline std::span<const T> previous() const noexcept {
        return {slots_.data() + (hot_.capacity - hot_.current_base), hot_.previous};
    }
    inline std::uint32_t capacity() const noexcept { return hot_.capacity; }
    inline std::uint32_t dropped() const noexcept { return hot_.dropped; }

    // Frame boundary (world::advance): the current buffer becomes the previous one.
    inline void swap() noexcept {
        hot_.previous = std::min(hot_.cursor, hot_.capacity);
        hot_.current_base = hot_.capacity - hot_.current_base;
        clear_current();
    }
    inline result<void> sort_by_target() noexcept
        requires requires(const T &t) {
            { t.target } -> std::convertible_to<entity>;
        }
    {
        const std::uint32_t n = std::min(hot_.cursor, hot_.capacity);
        T *events = slots_.data() + hot_.current_base;
        T *scratch = slots_.data() + std::size_t{hot_.capacity} * 2;
        hoshino::radix_sort<32>(std::span<T>(events, n), std::span<T>(scratch, n),
                              [](const T &t) noexcept { return t.target.index(); })
            ?? [](hoshino::radix_error e) noexcept {
                using enum hoshino::radix_error;
                return match (e) {
                    case capacity_exhausted => error::capacity_exhausted;
                    case scratch_too_small => error::scratch_too_small;
                    case scratch_overlaps => error::scratch_overlaps;
                };
            };
        return {};
    }

    // Drops this frame's events (a consumer that drained them in the same frame).
    inline void clear_current() noexcept {
        if constexpr (requires { typename T::indexed_targets; })
            if (hot_.cursor > hot_.capacity)
                std::ranges::fill(pending_.view(pending_.capacity()), entity{});
        hot_.cursor = 0;
    }
    inline void clear() noexcept {
        clear_current();
        hot_.previous = hot_.current_base = hot_.dropped = 0;
    }

    // Snapshot state (:snapshot): both buffers' live events and the counters.
    template <class V> inline void visit_state(this auto &self, V &v) {
        if constexpr (V::restoring) self.clear_current();
        v.state(self.hot_.cursor);
        v.state(self.hot_.previous);
        v.local(self.hot_.current_base);
        v.state(self.hot_.dropped);
        if constexpr (V::restoring) {
            if (v.failed || (self.hot_.current_base && self.hot_.current_base != self.hot_.capacity) ||
                self.hot_.previous > self.hot_.capacity || self.hot_.cursor > self.hot_.capacity + 1) return v.fail();
        }
        v.state_span(self.slots_.data() + (self.hot_.capacity - self.hot_.current_base), self.hot_.previous);
        v.state_span(self.slots_.data() + self.hot_.current_base, std::min(self.hot_.cursor, self.hot_.capacity));
        if constexpr (requires { typename T::indexed_targets; }) {
            if (self.hot_.cursor > self.hot_.capacity)
                v.state_span(self.pending_.data(), self.pending_.capacity());
            if constexpr (V::restoring) {
                if (v.failed) return;
                auto valid = [&](entity e) {
                    return e.is_null() || (e.kind() == entity_kind::plain && e.generation() && e.index() < self.pending_.capacity());
                };
                for (const auto &event : self.current()) if (!valid(event.target)) return v.fail();
                for (const auto &event : self.previous()) if (!valid(event.target)) return v.fail();
                if (self.hot_.cursor > self.hot_.capacity)
                    for (std::size_t i = 0; i < self.pending_.capacity(); ++i)
                        if (!valid(self.pending_[i]) || (!self.pending_[i].is_null() && self.pending_[i].index() != i)) return v.fail();
            }
        }
    }

private:
    inline std::uint32_t claim() noexcept {
        std::atomic_ref cursor(hot_.cursor);
        auto at = cursor.load(std::memory_order_relaxed);
        while (at <= hot_.capacity &&
               !cursor.compare_exchange_weak(at, at + 1, std::memory_order_relaxed)) {}
        return at;
    }
    hot_header hot_;
    slab<T> slots_;
    slab<entity> pending_;
};
}
