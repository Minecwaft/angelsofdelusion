export module reisa:sparse_set;
import std;
import :core;
import :storage;

export namespace reisa {
template <class Value> class sparse_index {
public:
    struct alignas(64) hot_header {
        std::uint32_t size = 0;
        std::uint32_t capacity = 0;
        std::uint32_t sparse_extent = 0; // committed sparse entries
        std::uint32_t dense_extent = 0;  // dense entries committed in the handles and the owner's values
    };
    static constexpr std::uint32_t absent = ~0u;

    sparse_index() = default;
    sparse_index(sparse_index &&) noexcept = default;
    sparse_index &operator=(sparse_index &&) noexcept = default;

    inline static result<sparse_index> open(std::uint32_t capacity, std::uint32_t colour, std::uint32_t per = 1) noexcept {
        if (capacity == 0 || per == 0)
            return std::unexpected(error::invalid_argument);
        sparse_index s;
        s.hot_.capacity = capacity;
        s.sparse_ = slab<std::uint32_t>::open(capacity, 4)??;
        s.handles_ = slab<entity>::open(capacity, 5 + colour)??;
        s.values_ = slab<Value>::open(std::size_t{capacity} * per, 6 + 3 * colour)??;
        return s;
    }
    inline Value *value_data() noexcept { return values_.data(); }
    inline const Value *value_data() const noexcept { return values_.data(); }
    inline slab<Value> &value_slab() noexcept { return values_; }
    inline const slab<Value> &value_slab() const noexcept { return values_; }

    inline std::uint32_t size() const noexcept { return hot_.size; }
    inline std::uint32_t capacity() const noexcept { return hot_.capacity; }
    inline std::uint32_t position(entity e) const noexcept {
        const std::uint32_t i = e.index();
        if (i >= hot_.sparse_extent)
            return absent;
        const std::uint32_t s = sparse_.data()[i];
        return (s != 0 && s <= hot_.size && handles_.data()[s - 1] == e) ? s - 1 : absent;
    }
    inline entity handle(std::uint32_t k) const noexcept { return handles_.data()[k]; }
    inline entity *handle_data() noexcept { return handles_.data(); }
    inline std::span<const entity> handles() const noexcept { return {handles_.data(), hot_.size}; }

    // Inserts e at the end of the dense arrays, committing its handle and `per` value elements;
    // write_value(slot) stores the value before the sparse entry publishes it.
    template <class Write>
    [[gnu::always_inline]] inline result<void> insert(entity e, std::size_t per, Write &&write_value) noexcept {
        const std::uint32_t i = e.index();
        if (i >= hot_.capacity)
            return std::unexpected(error::invalid_argument);
        if (i >= hot_.sparse_extent) {
            sparse_.ensure(std::size_t{i} + 1)??;
            hot_.sparse_extent = static_cast<std::uint32_t>(sparse_.committed());
        }
        if (position(e) != absent)
            return std::unexpected(error::already_present);
        const std::uint32_t at = hot_.size;
        if (at >= hot_.dense_extent) {
            handles_.ensure(std::size_t{at} + 1)??;
            values_.ensure((std::size_t{at} + 1) * per)??;
            hot_.dense_extent = static_cast<std::uint32_t>(std::min(handles_.committed(), values_.committed() / per));
        }
        handles_.data()[at] = e;
        write_value(values_.data(), at);
        sparse_.data()[i] = at + 1;
        ++hot_.size;
        return {};
    }
    // Swap-remove of e. move_value(to, from) runs when the last entry fills the hole.
    template <class Move> [[gnu::always_inline]] inline result<void> release(entity e, Move &&move_value) noexcept {
        const std::uint32_t p = position(e);
        if (p == absent)
            return std::unexpected(error::component_missing);
        const std::uint32_t last = --hot_.size;
        if (p != last) {
            const entity moved = handles_.data()[last];
            handles_.data()[p] = moved;
            move_value(p, last);
            sparse_.data()[moved.index()] = p + 1;
        }
        sparse_.data()[e.index()] = 0;
        return {};
    }
    inline void swap(std::uint32_t i, std::uint32_t j) noexcept pre(i < hot_.size && j < hot_.size) {
        entity *h = handles_.data();
        std::swap(h[i], h[j]);
        sparse_.data()[h[i].index()] = i + 1;
        sparse_.data()[h[j].index()] = j + 1;
    }
    inline void clear() noexcept {
        for (std::uint32_t k = 0; k < hot_.size; ++k)
            sparse_.data()[handles_.data()[k].index()] = 0;
        hot_.size = 0;
    }
    inline std::size_t committed_bytes() const noexcept {
        return sparse_.committed_bytes() + handles_.committed_bytes() + values_.committed_bytes();
    }

    // Snapshot pieces, in the owner's order: the count, the dense handles, and (for owners that
    // save it) the local sparse array, validated against the handles on restore.
    template <class V> inline void visit_count(this auto &self, V &v) { v.state(self.hot_.size); }
    template <class V> inline void visit_handles(this auto &self, V &v) { v.state_array(self.handles_, self.hot_.size); }
    template <class V> inline void visit_sparse(this auto &self, V &v) {
        v.local(self.hot_.sparse_extent);
        v.local_array(self.sparse_, self.hot_.sparse_extent);
        if constexpr (V::restoring) {
            if (v.failed) return;
            for (std::size_t i = 0; i < self.hot_.sparse_extent; ++i) {
                const auto pos = self.sparse_[i];
                if (pos && (pos > self.hot_.size || self.handles_[pos - 1].index() != i)) return v.fail();
            }
            for (std::uint32_t k = 0; k < self.hot_.size; ++k) {
                const auto e = self.handles_[k];
                if (e.kind() != entity_kind::plain || !e.generation() ||
                    e.index() >= self.hot_.sparse_extent || self.sparse_[e.index()] != k + 1) return v.fail();
            }
            std::fill(self.sparse_.data() + self.hot_.sparse_extent, self.sparse_.data() + self.sparse_.committed(), 0u);
        }
    }
    // Restore without a saved sparse array: commits room for `size` handles before they are read.
    inline bool reserve_restored() noexcept {
        return hot_.size <= hot_.capacity && handles_.ensure(std::max(1u, hot_.size));
    }
    // Rebuilds the sparse array from the restored handles.
    inline bool rebuild_sparse() noexcept {
        std::uint32_t extent = 0;
        for (std::uint32_t k = 0; k < hot_.size; ++k) {
            const auto e = handles_[k];
            if (e.index() >= hot_.capacity || !e.generation() || e.kind() != entity_kind::plain) return false;
            extent = std::max(extent, e.index() + 1);
        }
        if (!sparse_.ensure(std::max(1u, extent))) return false;
        std::memset(sparse_.data(), 0, sparse_.committed() * sizeof(std::uint32_t));
        hot_.sparse_extent = static_cast<std::uint32_t>(sparse_.committed());
        for (std::uint32_t k = 0; k < hot_.size; ++k) {
            auto &pos = sparse_[handles_[k].index()];
            if (pos) return false;
            pos = k + 1;
        }
        return true;
    }
    // After a restore, the dense entries committed in both the handles and the values.
    inline void restored_extent(std::size_t per) noexcept {
        hot_.dense_extent = static_cast<std::uint32_t>(std::min(handles_.committed(), values_.committed() / per));
    }

private:
    hot_header hot_;
    slab<std::uint32_t> sparse_;
    slab<entity> handles_;
    slab<Value> values_;
};

template <class T> class sparse_set_store {
public:
    using component_type = T;
    using hot_header = typename sparse_index<T>::hot_header;

    sparse_set_store() = default;
    sparse_set_store(sparse_set_store &&) noexcept = default;
    sparse_set_store &operator=(sparse_set_store &&) noexcept = default;

    inline static result<sparse_set_store> open(std::uint32_t capacity, std::uint32_t colour = 0) noexcept {
        sparse_set_store s;
        s.index_ = sparse_index<T>::open(capacity, colour)??;
        return s;
    }

    inline std::uint32_t size() const noexcept { return index_.size(); }

    inline bool contains(entity e) const noexcept { return index_.position(e) != sparse_index<T>::absent; }
    // The dense slot of e, or ~0u (owning groups).
    inline std::uint32_t slot_of(entity e) const noexcept { return index_.position(e); }
    // Exchanges dense slots i and j (owning groups keep their members at the front).
    inline void swap_slots(std::uint32_t i, std::uint32_t j) noexcept {
        if (i == j)
            return;
        index_.swap(i, j);
        std::swap(index_.value_data()[i], index_.value_data()[j]);
    }
    inline entity *handle_data() noexcept { return index_.handle_data(); }
    inline T *value_data() noexcept { return index_.value_data(); }

    inline const T *find(entity e) const noexcept {
        const std::uint32_t p = index_.position(e);
        return p == sparse_index<T>::absent ? nullptr : index_.value_data() + p;
    }
    inline T *find_mut(entity e) noexcept {
        const std::uint32_t p = index_.position(e);
        return p == sparse_index<T>::absent ? nullptr : index_.value_data() + p;
    }

    inline result<void> insert(entity e, const T &value) noexcept {
        return index_.insert(e, 1, [&](T *values, std::uint32_t at) noexcept { values[at] = value; });
    }

    // Swap-remove: the last element moves into the hole.
    inline result<void> erase(entity e) noexcept {
        return index_.release(e, [&](std::uint32_t to, std::uint32_t from) noexcept {
            index_.value_data()[to] = index_.value_data()[from];
        });
    }

    inline void clear() noexcept { index_.clear(); }

    // The dense arrays, for iteration (index k of both belongs to one entity).
    inline std::span<const entity> handles() const noexcept { return index_.handles(); }
    inline std::span<T> values() noexcept { return {index_.value_data(), index_.size()}; }
    inline std::span<const T> values() const noexcept { return {index_.value_data(), index_.size()}; }

    template <class Fn> inline void for_each(Fn &&fn) const {
        const auto h = index_.handles();
        for (std::uint32_t k = 0; k < h.size(); ++k)
            fn(h[k], index_.value_data()[k]);
    }

    inline backend_stats stats() const noexcept {
        return {index_.size(), index_.capacity(), index_.committed_bytes()};
    }

    template <class V> inline void visit_state(this auto &self, V &v) {
        self.index_.visit_count(v);
        self.index_.visit_handles(v);
        v.state_array(self.index_.value_slab(), self.index_.size());
        self.index_.visit_sparse(v);
        if constexpr (V::restoring)
            self.index_.restored_extent(1);
    }

private:
    sparse_index<T> index_;
};

// A sparse set of fixed-size byte values (runtime sparse_set components, :dynamic): the
// sparse index of sparse_set_store with the element size chosen at open().
class byte_sparse_set {
public:
    byte_sparse_set() = default;
    byte_sparse_set(byte_sparse_set &&) noexcept = default;
    byte_sparse_set &operator=(byte_sparse_set &&) noexcept = default;

    inline static result<byte_sparse_set> open(std::uint32_t capacity, std::uint32_t size, std::uint32_t colour = 0) noexcept {
        if (size == 0)
            return std::unexpected(error::invalid_argument);
        byte_sparse_set s;
        s.index_ = sparse_index<std::byte>::open(capacity, colour, size)??;
        s.size_ = size;
        return s;
    }
    inline bool is_open() const noexcept { return size_ != 0; }
    inline std::uint32_t count() const noexcept { return index_.size(); }
    inline std::uint32_t value_size() const noexcept { return size_; }
    inline bool contains(entity e) const noexcept { return index_.position(e) != sparse_index<std::byte>::absent; }
    inline std::byte *find(entity e) noexcept {
        const std::uint32_t p = index_.position(e);
        return p == sparse_index<std::byte>::absent ? nullptr : index_.value_data() + std::size_t{p} * size_;
    }
    inline const std::byte *find(entity e) const noexcept {
        const std::uint32_t p = index_.position(e);
        return p == sparse_index<std::byte>::absent ? nullptr : index_.value_data() + std::size_t{p} * size_;
    }
    // `value`: size bytes, or empty for zeroes.
    inline result<void> insert(entity e, std::span<const std::byte> value) noexcept {
        if (!value.empty() && value.size() != size_)
            return std::unexpected(error::invalid_argument);
        return index_.insert(e, size_, [&](std::byte *values, std::uint32_t at) noexcept {
            std::byte *dst = values + std::size_t{at} * size_;
            if (value.empty())
                std::memset(dst, 0, size_);
            else
                std::memcpy(dst, value.data(), size_);
        });
    }
    inline result<void> erase(entity e) noexcept {
        return index_.release(e, [&](std::uint32_t to, std::uint32_t from) noexcept {
            std::memcpy(index_.value_data() + std::size_t{to} * size_, index_.value_data() + std::size_t{from} * size_, size_);
        });
    }
    inline void clear() noexcept { index_.clear(); }
    inline entity handle(std::uint32_t k) const noexcept { return index_.handle(k); }
    inline std::span<std::byte> value(std::uint32_t k) noexcept { return {index_.value_data() + std::size_t{k} * size_, size_}; }

    // Snapshot state: the dense handles and values; the sparse index is rebuilt from them.
    template <class V> inline void visit_state(this auto &self, V &v) {
        auto &index = self.index_;
        index.visit_count(v);
        if constexpr (V::restoring) {
            if (!index.reserve_restored() ||
                !index.value_slab().ensure(std::size_t{std::max(1u, index.size())} * self.size_)) {
                v.fail();
                return;
            }
        }
        index.visit_handles(v);
        v.state_span(index.value_data(), std::size_t{index.size()} * self.size_);
        if constexpr (V::restoring) {
            if (v.failed) return;
            if (!index.rebuild_sparse()) return v.fail();
            index.restored_extent(self.size_);
        }
    }

private:
    sparse_index<std::byte> index_;
    std::uint32_t size_ = 0;
};
}
