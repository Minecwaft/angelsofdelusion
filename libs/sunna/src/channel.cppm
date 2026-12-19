export module sunna:channel;
import std;
import :api;
import :wire;


export namespace sunna {
// Sender side of one reliable class on one channel: which message sequences may be sent and which have been acknowledged.
using sequence_ring = hoshino::sliding_window<std::dynamic_extent, hoshino::window_anchor::base>;
class send_window {
public:
    send_window() = default;
    explicit send_window(std::uint32_t w, detail::allocation_status* status=nullptr) {
        if (status && status->failed) return;
        if (auto ring = sequence_ring::open(w)) {
            acked_ = std::move(*ring);
            if (status) status->bytes += (acked_.width() + 63) / 64 * 8;
        } else if (status)
            status->failed = true;
    }

    inline void reset() noexcept {
        acked_.reset();
        next_ = 0;
    }
    inline bool full() const noexcept { return next_ - acked_.base() >= acked_.width(); }
    inline std::uint32_t claim() noexcept { return next_++; }
    inline std::uint32_t base() const noexcept { return acked_.base(); }
    inline std::uint32_t outstanding() const noexcept { return next_ - acked_.base(); }
    inline void ack(std::uint32_t seq) noexcept {
        if (!seq_ge(seq, acked_.base()) || !seq_gt(next_, seq))
            return;
        acked_.mark(seq, next_);
    }

private:
    sequence_ring acked_;
    std::uint32_t next_ = 0;
};

// Receiver side of reliable_unordered: exactly-once over a window of W sequences.
class unordered_filter {
public:
    unordered_filter() = default;
    explicit unordered_filter(std::uint32_t w, detail::allocation_status* status=nullptr) {
        if (status && status->failed) return;
        if (auto ring = sequence_ring::open(w)) {
            seen_ = std::move(*ring);
            if (status) status->bytes += (seen_.width() + 63) / 64 * 8;
        } else if (status)
            status->failed = true;
    }

    inline void reset() noexcept { seen_.reset(); }
    enum class verdict : std::uint8_t { fresh, duplicate, beyond };
    inline verdict classify(std::uint32_t seq) const noexcept {
        return match (seen_.classify(seq)) -> verdict {
            case hoshino::window_verdict::fresh => verdict::fresh;
            case hoshino::window_verdict::duplicate or hoshino::window_verdict::stale => verdict::duplicate;
            // The sender's window forbids this; refuse rather than drop.
            case hoshino::window_verdict::beyond => verdict::beyond;
        };
    }
    // Marks `seq` received. Precondition: classify(seq) == fresh.
    inline void mark(std::uint32_t seq) noexcept { seen_.mark(seq); }

private:
    sequence_ring seen_;
};

// Receiver side of sequenced: newer than anything delivered, or dropped.
struct sequenced_filter {
    std::uint32_t latest = 0;
    bool any = false;
    constexpr bool accept(std::uint32_t seq) noexcept {
        if (any && !seq_gt(seq, latest))
            return false;
        latest = seq;
        any = true;
        return true;
    }
};

class ordered_ring {
public:
    struct entry {
        std::uint32_t seq = 0;
        std::uint32_t slab = 0;
        std::uint16_t length = 0;
        bool occupied = false;
    };
    enum class verdict : std::uint8_t { deliver_now, duplicate, stash, beyond };

    ordered_ring() = default;
    explicit ordered_ring(std::uint32_t w, detail::allocation_status* status=nullptr) : entries_(w,status), mask_(w - 1) {}
    inline void reset() noexcept {
        std::ranges::fill(entries_, entry{});
        next_ = stashed_ = 0;
    }

    inline verdict classify(std::uint32_t seq) const noexcept {
        if (seq == next_)
            return verdict::deliver_now;
        if (!seq_gt(seq, next_))
            return verdict::duplicate;
        if (static_cast<std::uint32_t>(seq - next_) > mask_)
            return verdict::beyond;
        const auto &e = entries_[seq & mask_];
        return e.occupied && e.seq == seq ? verdict::duplicate : verdict::stash;
    }
    inline void stash(std::uint32_t seq, std::uint32_t slab, std::uint16_t length) noexcept {
        entries_[seq & mask_] = {seq, slab, length, true};
        ++stashed_;
    }
    inline std::uint32_t next() const noexcept { return next_; }
    inline void advance() noexcept { ++next_; }
    // Takes the stashed entry for next() if it arrived; the caller delivers it and calls advance().
    inline std::optional<entry> ready() noexcept {
        if (stashed_ == 0)
            return std::nullopt;
        auto &e = entries_[next_ & mask_];
        if (!e.occupied || e.seq != next_)
            return std::nullopt;
        e.occupied = false;
        --stashed_;
        return e;
    }
    inline std::uint32_t stashed() const noexcept { return stashed_; }

private:
    detail::fixed_array<entry> entries_;
    std::uint32_t mask_ = 0, next_ = 0, stashed_ = 0;
};

// All fragments except the last have a fixed size, so arrival order cannot change their offsets.
struct transport_memory_stats {
    std::size_t reserved_bytes{}, committed_bytes{}, active_payload_bytes{}, peak_payload_bytes{};
    unsigned active_peers{};
    std::uint64_t allocation_failures{};
};
// Fixed-width payload blocks shared by every peer's reassembly and retransmit buffers.
class transport_blocks {
    struct block {};
    hoshino::slot_pool<block, transport_blocks> slots_;
    detail::fixed_array<std::byte> data_;
    unsigned width_{};
    transport_memory_stats* stats_{};
public:
    using handle = hoshino::handle<transport_blocks>;
    transport_blocks(unsigned count,unsigned width,transport_memory_stats& stats,detail::allocation_status* status)
        :data_(std::size_t(count)*width,status),width_(width),stats_(&stats) {
        if(status && status->failed) return;
        if(auto pool=hoshino::slot_pool<block, transport_blocks>::open(count)) slots_=std::move(*pool);
        else if(status) status->failed=true;
    }
    inline bool available(unsigned n) noexcept {
        if(n<=slots_.capacity()-slots_.size()) return true;
        ++stats_->allocation_failures;
        return false;
    }
    inline handle take() noexcept pre(!slots_.full()) {
        stats_->active_payload_bytes+=width_;
        stats_->peak_payload_bytes=std::max(stats_->peak_payload_bytes,stats_->active_payload_bytes);
        return *slots_.emplace();
    }
    inline void release(handle& h) noexcept {
        if(!slots_.erase(h)) return;
        stats_->active_payload_bytes-=width_;
        h={};
    }
    inline std::span<std::byte> view(handle h) noexcept {
        if(!slots_.contains(h)) return {};
        return data_.window(std::size_t(h.slot)*width_,width_);
    }
};
class payload_slots {
    transport_blocks* pool_{};
    detail::fixed_array<transport_blocks::handle> refs_;
    detail::fixed_array<std::byte> data_;
    unsigned width_;
public:
    payload_slots()=default;
    payload_slots(unsigned count,unsigned width,detail::allocation_status* status,transport_blocks* pool)
        :pool_(pool),refs_(pool?count:0,status),data_(pool?0:std::size_t(count)*width,status),width_(width) {}
    inline bool available(unsigned n) noexcept { return !pool_ || pool_->available(n); }
    inline void acquire(unsigned i) noexcept { if(pool_) refs_[i]=pool_->take(); }
    inline void release(unsigned i) noexcept { if(pool_) pool_->release(refs_[i]); }
    inline void reset() noexcept { for(auto& ref:refs_) pool_->release(ref); }
    inline std::span<std::byte> block(unsigned i) noexcept {
        return pool_?pool_->view(refs_[i]):data_.window(std::size_t(i)*width_,width_);
    }
    inline auto data() noexcept {return block(0).data();}
    inline std::size_t size() const noexcept {return width_;}
    inline auto window(std::size_t offset,std::size_t count) noexcept {return block(0).subspan(offset,count);}
};
class reassembly {
public:
    enum class status : std::uint8_t { incomplete, complete, duplicate, invalid, no_slot };
    struct outcome {
        status what = status::invalid;
        std::uint32_t slot = 0;
        std::span<const std::byte> message{}; // valid until release(slot)
    };

    reassembly() = default;
    reassembly(std::uint32_t slots, std::uint32_t max_message_bytes, detail::allocation_status* status=nullptr,transport_blocks* pool=nullptr)
        : slots_(slots,status), arena_(slots,max_message_bytes,status,pool), max_bytes_(max_message_bytes) {}

    inline outcome insert(std::uint8_t channel, bool reliable, const proto::fragment_header &f,
                          std::span<const std::byte> payload, usec now) noexcept {
        constexpr std::uint32_t stride = proto::max_fragment_payload;
        if (f.count < 2 || f.count > proto::max_fragments || f.index >= f.count || f.total_bytes > max_bytes_ ||
            f.total_bytes <= std::uint32_t{f.count - 1u} * stride || f.total_bytes > std::uint32_t{f.count} * stride)
            return {status::invalid};
        const std::uint32_t expected =
            f.index + 1u == f.count ? f.total_bytes - std::uint32_t{f.count - 1u} * stride : stride;
        if (payload.size() != expected)
            return {status::invalid};

        std::uint32_t s = find(channel, f.message_id);
        if (s == none) {
            s = acquire(reliable);
            if (s == none)
                return {status::no_slot};
            auto &n = slots_[s];
            if(!n.active) {
                if(!arena_.available(1)) return {status::no_slot};
                arena_.acquire(s);
            }
            n = {};
            n.active = true;
            n.reliable = reliable;
            n.channel = channel;
            n.message_id = f.message_id;
            n.count = f.count;
            n.total = f.total_bytes;
        }
        auto &sl = slots_[s];
        if (sl.reliable!=reliable || sl.count != f.count || sl.total != f.total_bytes)
            return {status::invalid};
        sl.touched = now;
        if ((sl.received[f.index >> 6] >> (f.index & 63)) & 1u)
            return {status::duplicate, s};
        sl.received[f.index >> 6] |= std::uint64_t{1} << (f.index & 63);
        std::ranges::copy(payload, arena_.block(s).subspan(std::size_t{f.index} * stride,
                                                 payload.size()).begin());
        if (++sl.got != sl.count)
            return {status::incomplete, s};
        return {status::complete, s, arena_.block(s).first(sl.total)};
    }
    inline void release(std::uint32_t slot) noexcept { arena_.release(slot); slots_[slot].active = false; }
    inline void reset() noexcept {
        arena_.reset();
        for (auto &s : slots_)
            s.active = false;
    }

    // Drops unreliable partials untouched since `now - timeout`.
    inline void expire(usec now, usec timeout) noexcept {
        for (std::size_t i = 0; i < slots_.size(); ++i) {
            auto &s = slots_[i];
            if (s.active && !s.reliable && now - s.touched > timeout)
                release(i);
        }
    }
    inline std::uint32_t active() const noexcept {
        std::uint32_t n = 0;
        for (std::size_t i = 0; i < slots_.size(); ++i)
            n += slots_[i].active ? 1u : 0u;
        return n;
    }

private:
    static constexpr std::uint32_t none = ~0u;
    struct slot {
        bool active = false, reliable = false;
        std::uint8_t channel = 0;
        std::uint16_t count = 0, got = 0;
        std::uint32_t message_id = 0, total = 0;
        usec touched{0};
        std::array<std::uint64_t, proto::max_fragments / 64> received{};
    };

    inline std::uint32_t find(std::uint8_t channel, std::uint32_t id) const noexcept {
        for (std::uint32_t i = 0; i < slots_.size(); ++i)
            if (slots_[i].active && slots_[i].channel == channel && slots_[i].message_id == id)
                return i;
        return none;
    }
    inline std::uint32_t acquire(bool) noexcept {
        std::uint32_t victim = none;
        for (std::uint32_t i = 0; i < slots_.size(); ++i) {
            const auto &s = slots_[i];
            if (!s.active)
                return i;
            if (!s.reliable && (victim == none || s.touched < slots_[victim].touched))
                victim = i;
        }
        return victim; // an unreliable partial, or none when every slot holds a reliable partial
    }

    detail::fixed_array<slot> slots_;
    payload_slots arena_;
    std::uint32_t max_bytes_ = 0;
};
}
