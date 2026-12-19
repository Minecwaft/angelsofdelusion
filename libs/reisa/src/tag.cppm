export module reisa:tag;
import std;
import :core;
import :storage;

export namespace reisa {
template <class T> class tag_store {
    static_assert(std::is_empty_v<T>, "reisa: tag_store holds empty types only");

public:
    using component_type = T;
    struct alignas(64) hot_header {
        std::uint32_t size = 0;
        std::uint32_t capacity = 0;
        std::uint32_t word_extent = 0;
    };

    tag_store() = default;
    tag_store(tag_store &&) noexcept = default;
    tag_store &operator=(tag_store &&) noexcept = default;

    inline static result<tag_store> open(std::uint32_t capacity) noexcept {
        if (capacity == 0)
            return std::unexpected(error::invalid_argument);
        tag_store s;
        s.hot_.capacity = capacity;
        s.words_ = slab<std::uint64_t>::open((capacity - 1) / 64 + 1, 2)??;
        // One bit per entity. Commit once, but retain the sparse iteration extent.
        s.words_.ensure(s.words_.capacity())??;
        return s;
    }

    inline std::uint32_t size() const noexcept { return hot_.size; }

    inline bool contains(entity e) const noexcept {
        const std::uint32_t w = e.index() / 64;
        return w < hot_.word_extent && ((words_.data()[w] >> (e.index() % 64)) & 1u);
    }
    // The bit for an index, for query filters (the caller has checked liveness).
    inline bool test(std::uint32_t index) const noexcept {
        const std::uint32_t w = index / 64;
        return w < hot_.word_extent && ((words_.data()[w] >> (index % 64)) & 1u);
    }
    inline std::span<const std::uint64_t> words() const noexcept { return {words_.data(), hot_.word_extent}; }

    inline const T *find(entity e) const noexcept { return contains(e) ? &instance : nullptr; }
    inline T *find_mut(entity e) noexcept { return contains(e) ? &instance : nullptr; }

    inline result<void> insert(entity e, const T &) noexcept {
        const std::uint32_t i = e.index();
        if (i >= hot_.capacity)
            return std::unexpected(error::invalid_argument);
        const std::uint32_t w = i / 64;
        while(hot_.word_extent<=w) words_.data()[hot_.word_extent++]=0;
        const std::uint64_t bit = std::uint64_t{1} << (i % 64);
        if (words_.data()[w] & bit)
            return std::unexpected(error::already_present);
        words_.data()[w] |= bit;
        ++hot_.size;
        return {};
    }

    inline result<void> erase(entity e) noexcept {
        if (!contains(e))
            return std::unexpected(error::component_missing);
        words_.data()[e.index() / 64] &= ~(std::uint64_t{1} << (e.index() % 64));
        --hot_.size;
        return {};
    }

    inline void clear() noexcept {
        for (std::uint32_t w = 0; w < hot_.word_extent; ++w)
            words_.data()[w] = 0;
        hot_.size = 0;
    }

    // Visits set bits; the handle carries the index only (generation 0), see the header comment.
    template <class Fn> inline void for_each(Fn &&fn) const {
        for (std::uint32_t w = 0; w < hot_.word_extent; ++w)
            for (std::uint64_t m = words_.data()[w]; m != 0; m &= m - 1)
                fn(entity::make(w * 64 + static_cast<std::uint32_t>(std::countr_zero(m)), 0), instance);
    }

    inline backend_stats stats() const noexcept { return {hot_.size, hot_.capacity, words_.committed_bytes()}; }

    template <class V> inline void visit_state(this auto &self, V &v) {
        // Hashed: the words up to the last non-zero one (the committed extent depends on history).
        v.state(self.hot_.size);
        if constexpr (!V::restoring) {
            std::uint32_t used = self.hot_.word_extent;
            while (used > 0 && self.words_.data()[used - 1] == 0)
                --used;
            v.hash_only(&used, 1);
            v.hash_only(self.words_.data(), used);
        }
        v.local(self.hot_.word_extent);
        v.local_array(self.words_, self.hot_.word_extent);
        if constexpr (V::restoring) {
            if (v.failed) return;
            std::uint32_t count = 0;
            for (std::uint32_t i = 0; i < self.hot_.word_extent; ++i) {
                const auto remaining = self.hot_.capacity - i * 64;
                if (remaining < 64 && (self.words_[i] >> remaining)) return v.fail();
                count += std::popcount(self.words_[i]);
            }
            if (count != self.hot_.size) return v.fail();
            std::fill(self.words_.data() + self.hot_.word_extent, self.words_.data() + self.words_.committed(), 0ull);
        }
    }

private:
    // Empty: no state is ever read or written through it.
    static inline T instance{};

    hot_header hot_;
    slab<std::uint64_t> words_;
};
}
