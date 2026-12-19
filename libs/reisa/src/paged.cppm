export module reisa:paged;
import std;
import :core;
import :storage;

export namespace reisa {
template <class T> class paged_store {
public:
    using component_type = T;
    static constexpr std::uint32_t slots = 64;

    struct page {
        std::uint64_t mask;        // occupied slots
        std::uint32_t span;        // directory index this page serves
        std::uint32_t next_free;   // free list link (page id + 1), while free
        std::array<entity, slots> handles;
        std::array<T, slots> values;
    };
    struct alignas(64) hot_header {
        std::uint32_t size = 0;
        std::uint32_t capacity = 0;
        std::uint32_t pages_used = 0;   // high-water mark of the page pool
        std::uint32_t free_head = 0;    // page id + 1; 0 when empty
        std::uint32_t directory_extent = 0;
        std::uint32_t pages_extent = 0;
    };

    paged_store() = default;
    paged_store(paged_store &&) noexcept = default;
    paged_store &operator=(paged_store &&) noexcept = default;

    inline static result<paged_store> open(std::uint32_t capacity) noexcept {
        if (capacity == 0)
            return std::unexpected(error::invalid_argument);
        paged_store s;
        s.hot_.capacity = capacity;
        const std::uint32_t spans = (capacity - 1) / slots + 1;
        s.directory_ = slab<std::uint32_t>::open(spans, 7)??;
        s.pages_ = slab<page>::open(spans, 0)??;
        return s;
    }

    inline std::uint32_t size() const noexcept { return hot_.size; }
    inline bool contains(entity e) const noexcept { return slot_of(e) != nullptr; }

    inline const T *find(entity e) const noexcept {
        const page *p = slot_of(e);
        return p ? &p->values[e.index() % slots] : nullptr;
    }
    inline T *find_mut(entity e) noexcept {
        page *p = const_cast<page *>(slot_of(e));
        return p ? &p->values[e.index() % slots] : nullptr;
    }

    inline result<void> insert(entity e, const T &value) noexcept {
        const std::uint32_t i = e.index();
        if (i >= hot_.capacity)
            return std::unexpected(error::invalid_argument);
        const std::uint32_t d = i / slots;
        if (d >= hot_.directory_extent) {
            directory_.ensure(std::size_t{d} + 1)??;
            hot_.directory_extent = static_cast<std::uint32_t>(directory_.committed());
        }
        std::uint32_t id = directory_.data()[d];
        if (id == 0) {
            id = take_page(d)??;
            directory_.data()[d] = id;
        }
        page &p = pages_.data()[id - 1];
        const std::uint64_t bit = std::uint64_t{1} << (i % slots);
        if (p.mask & bit)
            return std::unexpected(error::already_present);
        p.mask |= bit;
        p.handles[i % slots] = e;
        p.values[i % slots] = value;
        ++hot_.size;
        return {};
    }

    inline result<void> erase(entity e) noexcept {
        page *p = const_cast<page *>(slot_of(e));
        if (!p)
            return std::unexpected(error::component_missing);
        p->mask &= ~(std::uint64_t{1} << (e.index() % slots));
        --hot_.size;
        if (p->mask == 0) {
            const std::uint32_t id = directory_.data()[p->span];
            directory_.data()[p->span] = 0;
            p->next_free = hot_.free_head;
            hot_.free_head = id;
        }
        return {};
    }

    inline void clear() noexcept {
        for (std::uint32_t d = 0; d < hot_.directory_extent; ++d)
            directory_.data()[d] = 0;
        hot_.pages_used = 0;
        hot_.free_head = 0;
        hot_.size = 0;
    }

    template <class Fn> inline void for_each(Fn &&fn) const {
        for (std::uint32_t id = 0; id < hot_.pages_used; ++id) {
            const page &p = pages_.data()[id];
            for (std::uint64_t m = p.mask; m != 0; m &= m - 1) {
                const auto s = static_cast<std::uint32_t>(std::countr_zero(m));
                fn(p.handles[s], p.values[s]);
            }
        }
    }

    inline backend_stats stats() const noexcept {
        return {hot_.size, hot_.capacity, directory_.committed_bytes() + pages_.committed_bytes()};
    }

    template <class V> inline void visit_state(this auto &self, V &v) {
        // Hashed: the occupied slots in logical directory order (vacated slots keep stale bytes).
        v.state(self.hot_.size);
        if constexpr (!V::restoring)
            for (std::uint32_t d = 0; d < self.hot_.directory_extent; ++d) {
                if (!self.directory_[d]) continue;
                const page &p = self.pages_[self.directory_[d] - 1];
                for (std::uint64_t m = p.mask; m != 0; m &= m - 1) {
                    const auto k = static_cast<std::uint32_t>(std::countr_zero(m));
                    v.hash_only(&p.handles[k], 1);
                    v.hash_only(&p.values[k], 1);
                }
            }
        v.local(self.hot_.pages_used);
        v.local(self.hot_.free_head);
        v.local(self.hot_.directory_extent);
        v.local_array(self.directory_, self.hot_.directory_extent);
        v.local_array(self.pages_, self.hot_.pages_used);
        if constexpr (V::restoring) {
            if (v.failed) return;
            std::uint32_t count = 0, seen = 0;
            for (std::uint32_t d = 0; d < self.hot_.directory_extent; ++d) {
                const auto id = self.directory_[d];
                if (!id) continue;
                if (id > self.hot_.pages_used) return v.fail();
                const auto &p = self.pages_[id - 1];
                if (p.span != d || !p.mask || p.next_free) return v.fail();
                ++seen;
                for (auto m = p.mask; m; m &= m - 1) {
                    const auto k = std::countr_zero(m);
                    const auto e = p.handles[k];
                    if (e.index() != d * slots + k || e.index() >= self.hot_.capacity ||
                        !e.generation() || e.kind() != entity_kind::plain) return v.fail();
                    ++count;
                }
            }
            for (auto id = self.hot_.free_head; id; id = self.pages_[id - 1].next_free)
                if (id > self.hot_.pages_used || self.pages_[id - 1].mask || ++seen > self.hot_.pages_used) return v.fail();
            if (count != self.hot_.size || seen != self.hot_.pages_used) return v.fail();
            std::fill(self.directory_.data() + self.hot_.directory_extent, self.directory_.data() + self.directory_.committed(), 0u);
            self.hot_.pages_extent = static_cast<std::uint32_t>(self.pages_.committed());
        }
    }

private:
    inline const page *slot_of(entity e) const noexcept {
        const std::uint32_t i = e.index();
        const std::uint32_t d = i / slots;
        if (d >= hot_.directory_extent)
            return nullptr;
        const std::uint32_t id = directory_.data()[d];
        if (id == 0)
            return nullptr;
        const page &p = pages_.data()[id - 1];
        const std::uint32_t s = i % slots;
        return ((p.mask >> s) & 1u) && p.handles[s] == e ? &p : nullptr;
    }

    // A page id + 1 serving span d, from the free list or the pool's high-water mark.
    inline result<std::uint32_t> take_page(std::uint32_t d) noexcept {
        std::uint32_t id = hot_.free_head;
        if (id != 0) {
            hot_.free_head = pages_.data()[id - 1].next_free;
        } else {
            const std::uint32_t at = hot_.pages_used;
            if (at >= hot_.pages_extent) {
                pages_.ensure(std::size_t{at} + 1)??;
                hot_.pages_extent = static_cast<std::uint32_t>(pages_.committed());
            }
            ++hot_.pages_used;
            id = at + 1;
        }
        page &p = pages_.data()[id - 1];
        p.mask = 0;
        p.span = d;
        p.next_free = 0;
        return id;
    }

    hot_header hot_;
    slab<std::uint32_t> directory_;
    slab<page> pages_;
};
}
