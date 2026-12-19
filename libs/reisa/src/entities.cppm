export module reisa:entities;
import std;
import :core;

export namespace reisa {
struct pool_options {
    std::uint32_t capacity = 1u << 20;
    // A slot whose generation would exceed this is retired. Lowered only by tests, to reach
    // retirement quickly; must be in [1, entity::max_generation].
    std::uint32_t generation_limit = entity::max_generation;
};

class entity_pool {
public:
    static constexpr std::uint32_t max_capacity = 0xFFFFFFFEu;

    inline static result<entity_pool> open(pool_options options) noexcept {
        if (options.capacity == 0 || options.capacity > max_capacity || options.generation_limit == 0 ||
            options.generation_limit > entity::max_generation)
            return std::unexpected(error::invalid_argument);
        entity_pool pool;
        pool.capacity_ = options.capacity;
        pool.generation_limit_ = options.generation_limit;
        pool.slots_ = slab<std::uint32_t>::open(options.capacity, 0)??;
        pool.free_ = slab<std::uint32_t>::open(options.capacity, 1)??;
        return pool;
    }

    entity_pool() = default;
    entity_pool(entity_pool &&) noexcept = default;
    entity_pool &operator=(entity_pool &&) noexcept = default;

    inline std::uint32_t capacity() const noexcept { return capacity_; }
    inline std::uint32_t size() const noexcept { return live_; }
    // Slots handed out at least once; iteration bounds for slot-indexed storage.
    inline std::uint32_t high_water() const noexcept { return fresh_; }
    inline std::uint32_t retired() const noexcept { return retired_; }

    inline bool alive(entity e) const noexcept {
        return match (e) -> bool {
            case {.plain: [auto i, auto generation]} =>
                i < fresh_ && slots_[i] == (alive_bit | generation) && generation != 0;
            case _ => false;
        };
    }

    // The live handle currently in slot `index`, or null.
    inline entity at(std::uint32_t index) const noexcept {
        if (index >= fresh_ || (slots_[index] & alive_bit) == 0)
            return entity::null();
        return entity::make(index, slots_[index] & generation_mask);
    }

    inline result<entity> create() noexcept {
        std::uint32_t i;
        if (free_count_ != 0) {
            i = free_[free_head_];
            free_head_ = free_head_ + 1 == fresh_ ? 0 : free_head_ + 1;
            --free_count_;
        } else if (fresh_ < capacity_) {
            grow(fresh_ + 1)??;
            // The ring is empty whenever a fresh slot is taken, so its modulus (fresh_) can grow: restart it at 0.
            free_head_ = 0;
            i = fresh_++;
            slots_[i] = 0;
        } else {
            return std::unexpected(error::capacity_exhausted);
        }
        const std::uint32_t generation = (slots_[i] & generation_mask) + 1;
        slots_[i] = alive_bit | generation;
        ++live_;
        return entity::make(i, generation);
    }

    // Creates out.size() entities, or none: on failure nothing is created.
    inline result<void> create_n(std::span<entity> out) noexcept {
        if (out.size() > static_cast<std::size_t>(free_count_) + (capacity_ - fresh_))
            return std::unexpected(error::capacity_exhausted);
        const std::size_t from_free = std::min<std::size_t>(out.size(), free_count_);
        const std::size_t fresh = out.size() - from_free;
        grow(fresh_ + static_cast<std::uint32_t>(fresh))??;
        for (std::size_t k = 0; k < from_free; ++k) {
            const std::uint32_t i = free_[free_head_];
            free_head_ = free_head_ + 1 == fresh_ ? 0 : free_head_ + 1;
            const std::uint32_t generation = (slots_[i] & generation_mask) + 1;
            slots_[i] = alive_bit | generation;
            out[k] = entity::make(i, generation);
        }
        free_count_ -= static_cast<std::uint32_t>(from_free);
        if (fresh != 0)
            free_head_ = 0; // ring drained (see create())
        // Fresh slots: generation 1, written as a dense run (vectorizes).
        std::uint32_t *slots = slots_.data() + fresh_;
        for (std::size_t k = 0; k < fresh; ++k)
            slots[k] = alive_bit | 1u;
        for (std::size_t k = 0; k < fresh; ++k)
            out[from_free + k] = entity::make(fresh_ + static_cast<std::uint32_t>(k), 1u);
        fresh_ += static_cast<std::uint32_t>(fresh);
        live_ += static_cast<std::uint32_t>(out.size());
        return {};
    }

    inline result<void> destroy(entity e) noexcept {
        if (!alive(e)) [[unlikely]]
            return std::unexpected(error::entity_dead);
        release(e.index());
        return {};
    }

    // Destroys every handle in `es`; stale handles are skipped and counted in the result.
    inline std::uint32_t destroy_n(std::span<const entity> es) noexcept {
        std::uint32_t stale = 0;
        for (entity e : es) {
            if (alive(e))
                release(e.index());
            else
                ++stale;
        }
        return stale;
    }

    // Destroys every live entity. Generations are kept (and advanced), so no handle issued before
    // clear() is ever alive again. Slots are reused in index order afterwards.
    inline void clear() noexcept {
        free_head_ = 0;
        free_count_ = 0;
        retired_ = 0;
        std::uint32_t *slots = slots_.data();
        std::uint32_t *free = free_.data();
        using V = std::simd::vec<std::uint32_t, 16>;
        const V lane([](auto i) { return std::uint32_t(i); });
        for (std::uint32_t i = 0; i < fresh_;) {
            const auto n = std::min(16u, fresh_ - i);
            const V g = std::simd::partial_load<V>(slots+i, n) & generation_mask;
            std::simd::partial_store(g, slots+i, n);
            free_count_ += std::simd::compress_store(lane+i, free+free_count_, (lane < n) & (g < generation_limit_));
            i += n;
        }
        retired_ = fresh_ - free_count_;
        live_ = 0;
    }

    // Validate the issued prefix before exposing any entity. Replication also
    // needs the live mask for column validation, so emit it in the same pass.
    static bool validate_slots(std::span<const std::uint32_t> slots, unsigned live, unsigned retired,
                               unsigned limit, auto emit) noexcept {
        unsigned alive=0, exhausted=0, invalid=0;
        for(std::size_t base=0;base<slots.size();base+=64) {
            const auto n=std::min<std::size_t>(64,slots.size()-base);
            std::uint64_t bits=0;
            for(unsigned j=0;j<n;++j) {
                const auto word=slots[base+j], gen=word & generation_mask;
                invalid |= (word & ~(alive_bit|generation_mask)) | unsigned(!gen || gen>limit);
                bits |= std::uint64_t{word!=gen} << j;
                exhausted += word==limit;
            }
            emit(base/64,bits);
            alive+=std::popcount(bits);
        }
        return !invalid && alive==live && exhausted==retired;
    }
    static bool validate_fifo(std::span<const std::uint32_t> slots, std::span<const std::uint32_t> free,
                              unsigned limit, auto mark) noexcept {
        for(auto i:free)
            if(i>=slots.size() || slots[i]>=limit || !mark(i)) return false;
        return true;
    }

    template <class V> inline void visit_state(this auto &self, V &v) {
        v.state(self.fresh_);
        v.state(self.live_);
        v.state(self.free_count_);
        v.state(self.retired_);
        v.state_array(self.slots_, self.fresh_);
        // The free queue in order; a restore lays it out from the ring's start.
        if constexpr (V::restoring) {
            self.free_head_ = 0;
            if (v.failed || std::uint64_t{self.live_} + self.retired_ + self.free_count_ != self.fresh_ ||
                !self.free_.ensure(self.fresh_)) return v.fail();
            v.state_span(self.free_.data(), self.free_count_);
            if (v.failed) return;
            auto slots=self.slots_.view(self.fresh_);
            if(!validate_slots(slots,self.live_,self.retired_,self.generation_limit_,[](auto,auto){}))
                return v.fail();
            // Repeated indices encounter the temporary live bit on the next read.
            if(!validate_fifo(slots,self.free_.view(self.free_count_),self.generation_limit_,
                              [&](unsigned i) { slots[i]|=alive_bit; return true; })) return v.fail();
            for (auto i : self.free_.view(self.free_count_)) self.slots_[i] &= generation_mask;
        } else {
            const std::uint32_t first = std::min(self.free_count_, self.fresh_ - std::min(self.free_head_, self.fresh_));
            v.state_span(self.free_.data() + self.free_head_, first);
            v.state_span(self.free_.data(), self.free_count_ - first);
        }
    }
    inline void export_image(std::span<std::uint32_t> slots, std::span<std::uint32_t> free,
                             std::span<std::uint32_t, 4> meta) const noexcept
        pre(slots.size() >= fresh_ && free.size() >= fresh_) {
        meta[0] = fresh_;
        meta[1] = live_;
        meta[2] = free_count_;
        meta[3] = retired_;
        std::memcpy(slots.data(), slots_.data(), std::size_t{fresh_} * 4);
        std::ranges::fill(slots.subspan(fresh_), 0u);
        const std::uint32_t first = std::min(free_count_, fresh_ - std::min(free_head_, fresh_));
        std::memcpy(free.data(), free_.data() + free_head_, std::size_t{first} * 4);
        std::memcpy(free.data() + first, free_.data(), std::size_t{free_count_ - first} * 4);
        std::ranges::fill(free.subspan(free_count_), 0u);
    }
    // Replaces the pool with an image (invalid_argument for one that cannot be a pool state).
    inline result<void> assign_image(std::span<const std::uint32_t> slots, std::span<const std::uint32_t> free,
                                     std::span<const std::uint32_t, 4> meta) noexcept {
        const std::uint32_t fresh = meta[0], live = meta[1], free_count = meta[2], retired = meta[3];
        if (fresh > capacity_ || fresh > slots.size() || free_count > fresh || free.size() < free_count ||
            live > fresh || retired > fresh)
            return std::unexpected(error::invalid_argument);
        // The invariants visit_state checks on restore, checked on the image before anything is
        // written: every slot issued is live, retired or queued exactly once.
        if (std::uint64_t{live} + retired + free_count != fresh)
            return std::unexpected(error::invalid_argument);
        if(!validate_slots(slots.first(fresh),live,retired,generation_limit_,[](auto,auto){}) ||
           !validate_fifo(slots.first(fresh),free.first(free_count),generation_limit_,[](auto){return true;}))
            return std::unexpected(error::invalid_argument);
        if (fresh > fresh_)
            grow(fresh)??;
        std::memcpy(slots_.data(), slots.data(), std::size_t{fresh} * 4);
        std::memcpy(free_.data(), free.data(), std::size_t{free_count} * 4);
        fresh_ = fresh;
        live_ = live;
        free_count_ = free_count;
        free_head_ = 0;
        retired_ = retired;
        // A slot queued twice would be issued twice. Marking the copied slots rejects duplicates
        // without scratch; as with a failed restore, the pool is unusable until the next image.
        bool duplicate = false;
        for (const std::uint32_t i : free_.view(free_count_)) {
            duplicate |= (slots_[i] & alive_bit) != 0;
            slots_[i] |= alive_bit;
        }
        for (const std::uint32_t i : free_.view(free_count_)) slots_[i] &= generation_mask;
        if (duplicate) {
            fresh_ = live_ = free_count_ = retired_ = 0;
            return std::unexpected(error::invalid_argument);
        }
        return {};
    }
    // The raw slot word of index i (generation | alive bit), 0 past the extent.
    inline std::uint32_t slot_word(std::uint32_t i) const noexcept { return i < fresh_ ? slots_[i] : 0u; }
    static constexpr std::uint32_t word_of(entity e) noexcept { return alive_bit | e.generation(); }

    // Slots ever issued (indices below this may name a live entity).
    inline std::uint32_t extent() const noexcept { return fresh_; }

private:
    static constexpr std::uint32_t alive_bit = 0x8000'0000u;
    static constexpr std::uint32_t generation_mask = entity::max_generation;

    inline result<void> grow(std::uint32_t slots) noexcept {
        slots_.ensure(slots)??;
        return free_.ensure(slots);
    }

    inline void release(std::uint32_t i) noexcept {
        const std::uint32_t generation = slots_[i] & generation_mask;
        slots_[i] = generation; // alive bit cleared, generation kept
        --live_;
        if (generation >= generation_limit_) {
            ++retired_; // never reused: a later handle could otherwise equal an old one
            return;
        }
        std::uint32_t tail = free_head_ + free_count_;
        if (tail >= fresh_)
            tail -= fresh_;
        free_[tail] = i;
        ++free_count_;
    }

    slab<std::uint32_t> slots_;
    slab<std::uint32_t> free_;
    std::uint32_t capacity_ = 0;
    std::uint32_t generation_limit_ = entity::max_generation;
    std::uint32_t fresh_ = 0;
    std::uint32_t live_ = 0;
    std::uint32_t free_head_ = 0;
    std::uint32_t free_count_ = 0;
    std::uint32_t retired_ = 0;
};
}
