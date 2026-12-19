export module sunna:prediction;
import std;
import :api;

export namespace sunna {
template <class Row, unsigned Capacity> class reconciler {
    static_assert(Capacity > 0);
    std::array<Row, Capacity> rows_{};
    std::uint64_t confirmed_{}, head_{};

public:
    constexpr std::uint64_t confirmed() const noexcept { return confirmed_; }
    constexpr std::uint64_t head() const noexcept { return head_; }
    constexpr unsigned depth() const noexcept { return static_cast<unsigned>(head_ - confirmed_); }
    constexpr bool full() const noexcept { return depth() == Capacity; }
    // Drops every pending row; the timeline continues after `tick`.
    constexpr void reset(std::uint64_t tick) noexcept { confirmed_ = head_ = tick; }
    // Stores the row for head()+1 and returns that tick. Backpressure when Capacity rows wait or
    // the tick counter would wrap.
    constexpr result<std::uint64_t> push(const Row &r) noexcept {
        if (full() || head_ == ~std::uint64_t{}) return std::unexpected(error::backpressure);
        ++head_;
        rows_[head_ % Capacity] = r;
        return head_;
    }
    constexpr const Row &operator[](std::uint64_t tick) const noexcept pre(tick > confirmed_ && tick <= head_) {
        return rows_[tick % Capacity];
    }
    // The row last stored for `tick`, still readable after reset() until push() overwrites it.
    constexpr const Row &stored(std::uint64_t tick) const noexcept { return rows_[tick % Capacity]; }
    // Confirms through `tick`. Later rows stay pending; the head never falls behind the base.
    constexpr void confirm(std::uint64_t tick) noexcept {
        confirmed_ = tick;
        head_ = std::max(head_, tick);
    }
    template<class Model, class State>
    constexpr result<void> predict(State &state, const Row &row) noexcept {
        auto t=push(row)??;
        Model::advance(state,row,t);
        return {};
    }
    // Full authoritative value. A matching turn can simply confirm() without replay.
    template<class Model, class State>
    constexpr unsigned correct(std::uint64_t tick, State &state, const State &base) noexcept {
        state=base;
        confirm(tick);
        for(auto t=confirmed_;t<head_;) {
            ++t;
            Model::advance(state,rows_[t%Capacity],t);
        }
        return depth();
    }
    // Fallible worlds must rebuild both snapshots and row digests. Commit each replayed
    // row individually so a failed restore or advance leaves a usable prefix.
    template<class Restore, class Apply, class Replay>
    auto correct_next(Restore restore, Apply apply, Replay replay) noexcept
        -> std::expected<unsigned, typename decltype(restore(confirmed_))::error_type> {
        const auto count=depth();
        if(count) restore(confirmed_)??;
        reset(confirmed_);
        apply()??;
        reset(confirmed_+1);
        for(unsigned i=1;i<count;++i) replay(stored(confirmed_+i))??;
        return count;
    }
};
}
