export module reisa:change;
import std;
import :core;

export namespace reisa {
template <class T> struct changed {};
template <class T> struct added {};

// The world's change tick. Starts at 1, so the first run of every query sees everything.
using change_tick = std::uint32_t;

class removal_log {
public:
    removal_log() = default;
    removal_log(removal_log &&) noexcept = default;
    removal_log &operator=(removal_log &&) noexcept = default;

    inline static result<removal_log> open(std::uint32_t capacity) noexcept {
        removal_log l;
        l.capacity_ = capacity;
        l.entries_ = slab<entity>::open(capacity, 2)??;
        l.entries_.ensure(capacity)??;
        return l;
    }
    inline void record(entity e) noexcept {
        if (size_ < capacity_)
            entries_.data()[size_++] = e;
        else
            ++overflow_;
    }
    inline std::span<const entity> entries() const noexcept { return {entries_.data(), size_}; }
    inline std::uint32_t overflow() const noexcept { return overflow_; }
    inline void clear() noexcept {
        size_ = 0;
        overflow_ = 0;
    }

    template <class V> inline void visit_state(this auto &self, V &v) {
        v.state(self.size_);
        v.state(self.overflow_);
        if constexpr (V::restoring) if (self.size_ > self.capacity_) return v.fail();
        v.state_span(self.entries_.data(), std::min(self.size_, self.capacity_));
    }

private:
    slab<entity> entries_;
    std::uint32_t capacity_ = 0;
    std::uint32_t size_ = 0;
    std::uint32_t overflow_ = 0;
};
}
