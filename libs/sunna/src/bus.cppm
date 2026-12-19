export module sunna:bus;
import std;
import hoshino;
import :api;
import :address;
import :transport;
import :wire;

export namespace sunna {
inline constexpr std::uint32_t ppm = 1'000'000;

struct link_profile {
    std::uint32_t loss_ppm = 0;            // loss in the good state (or always, without bursts)
    std::uint32_t burst_enter_ppm = 0;     // per datagram: chance to enter the bad state
    std::uint32_t burst_exit_ppm = ppm;    // per datagram: chance to leave it
    std::uint32_t burst_loss_ppm = ppm;    // loss while in the bad state
    usec latency{0};
    usec jitter{0};                        // uniform extra delay in [0, jitter]
    std::uint32_t reorder_ppm = 0;         // chance of an extra reorder_delay
    usec reorder_delay{5000};
    std::uint32_t duplicate_ppm = 0;
    std::uint64_t bytes_per_second = 0;    // 0: unlimited
    std::uint32_t queue_bytes = 64 * 1024; // drop-tail queue behind a bandwidth limit
    std::uint16_t mtu = proto::path_mtu; // whole datagram; sealed ones reach proto::max_datagram
};

struct bus_config {
    std::uint64_t seed = 1;
    std::uint16_t max_nodes = 16;
    std::uint32_t capacity = 4096; // datagrams held at once (in flight and in inboxes)
    link_profile link{};           // initial profile of every link
};

struct bus_stats {
    std::uint64_t sent = 0;       // send() calls accepted
    std::uint64_t delivered = 0;  // datagrams handed to receive()
    std::uint64_t lost = 0;       // random loss
    std::uint64_t queue_drops = 0;
    std::uint64_t partition_drops = 0;
    std::uint64_t mtu_drops = 0;
    std::uint64_t unroutable = 0; // no such node
    std::uint64_t overflow = 0;   // bus capacity exhausted
    std::uint64_t duplicated = 0;
};

class memory_bus;

// A node's view of the bus; satisfies datagram_endpoint. Holds a non-owning reference: the bus
// must outlive its endpoints.
class bus_endpoint {
public:
    inline bus_endpoint(memory_bus &bus, std::uint16_t node) noexcept : bus_(bus), node_(node) {}

    inline address local_address() const noexcept { return address::bus_node(node_); }
    inline std::uint16_t node() const noexcept { return node_; }
    result<void> send(const address &to, std::span<const std::byte> head, std::span<const std::byte> body) noexcept;
    inline result<void> flush() noexcept { return {}; }
    template <class F> std::size_t receive(F &&sink, std::size_t max) noexcept;

private:
    std::reference_wrapper<memory_bus> bus_;
    std::uint16_t node_;
};

class memory_bus {
public:
    // Every slot holds the largest datagram any path carries (a sealed one is 1224 bytes).
    static constexpr std::size_t slot_bytes = proto::path_mtu;

    inline explicit memory_bus(const bus_config &config = {})
        : config_(config), rng_(config.seed), links_(std::size_t{config.max_nodes} * config.max_nodes),
          slots_(config.capacity), payload_(std::size_t{config.capacity} * slot_bytes),
          heap_(std::move(heap_type::open(config.capacity, earlier{this})).value_or(heap_type{})), free_(config.capacity),
          inboxes_(config.max_nodes), inbox_ring_(std::size_t{config.max_nodes} * config.capacity) {
        for (auto &l : links_)
            l.profile = config.link;
        for (std::uint32_t i = 0; i < config.capacity; ++i)
            free_[i] = config.capacity - 1 - i;
        free_count_ = config.capacity;
    }
    memory_bus(const memory_bus &) = delete;
    memory_bus &operator=(const memory_bus &) = delete;

    inline result<bus_endpoint> attach() noexcept {
        if (attached_ >= config_.max_nodes)
            return std::unexpected(error::capacity_exhausted);
        return bus_endpoint{*this, attached_++};
    }

    inline result<void> set_link(std::uint16_t from, std::uint16_t to, const link_profile &p) noexcept {
        if (from >= config_.max_nodes || to >= config_.max_nodes)
            return std::unexpected(error::invalid_argument);
        link(from, to).profile = p;
        return {};
    }
    inline result<void> set_path(std::uint16_t a, std::uint16_t b, const link_profile &p) noexcept {
        return set_link(a, b, p).and_then([&] { return set_link(b, a, p); });
    }

    // Drops everything sent from `a` to `b` or from `b` to `a` while now() is in [from, until).
    inline result<void> partition(std::uint16_t a, std::uint16_t b, usec from, usec until) noexcept {
        if (a >= config_.max_nodes || b >= config_.max_nodes || until <= from)
            return std::unexpected(error::invalid_argument);
        if (!partitions_.try_push_back({a, b, from, until}))
            return std::unexpected(error::capacity_exhausted);
        return {};
    }

    inline usec now() const noexcept { return now_; }
    inline void advance(usec dt) noexcept {
        now_ += dt;
        release_due();
    }
    inline void advance_to(usec t) noexcept {
        if (t > now_)
            now_ = t;
        release_due();
    }
    // The time of the next pending delivery, if any (lets a test skip idle time exactly).
    inline std::optional<usec> next_delivery() const noexcept {
        if (heap_.empty())
            return std::nullopt;
        return slots_[heap_.top()].deliver_at;
    }

    // CRC32C over every delivery so far: time, source, destination and bytes.
    inline std::uint32_t trace() const noexcept { return trace_; }
    inline const bus_stats &stats() const noexcept { return stats_; }

private:
    friend class bus_endpoint;

    struct link_state {
        link_profile profile;
        usec busy_until{0}; // bandwidth: when the link finishes serializing its queue
        bool bad = false;   // Gilbert-Elliott state
    };
    struct partition_window {
        std::uint16_t a, b;
        usec from, until;
    };
    struct slot {
        usec deliver_at{0};
        std::uint64_t order = 0; // send order; breaks ties so equal times stay deterministic
        std::uint16_t from = 0, to = 0;
        std::uint16_t size = 0;
    };
    struct inbox {
        std::uint32_t head = 0, count = 0;
    };

    inline bool chance(std::uint32_t p) noexcept { return p != 0 && (p >= ppm || rng_.next() % ppm < p); }
    inline std::uint64_t up_to(std::uint64_t n) noexcept { return n == 0 ? 0 : rng_.next() % (n + 1); }

    inline link_state &link(std::uint16_t from, std::uint16_t to) noexcept {
        return links_[std::size_t{from} * config_.max_nodes + to];
    }
    inline bool partitioned(std::uint16_t from, std::uint16_t to) const noexcept {
        for (const auto &p : partitions_) {
            const bool pair = (p.a == from && p.b == to) || (p.a == to && p.b == from);
            if (pair && now_ >= p.from && now_ < p.until)
                return true;
        }
        return false;
    }

    // Min-heap on (deliver_at, order), over slot indices.
    struct earlier {
        const memory_bus *bus;
        inline bool operator()(std::uint32_t x, std::uint32_t y) const noexcept {
            const auto &a = bus->slots_[x], &b = bus->slots_[y];
            return a.deliver_at != b.deliver_at ? a.deliver_at < b.deliver_at : a.order < b.order;
        }
    };
    using heap_type = hoshino::binary_heap<std::uint32_t, earlier>;

    inline std::span<std::byte> payload(std::uint32_t s) noexcept {
        return payload_.window(std::size_t{s} * slot_bytes, slot_bytes);
    }

    inline bool enqueue(std::uint16_t from, std::uint16_t to, usec at, std::span<const std::byte> head,
                 std::span<const std::byte> body) noexcept {
        if (free_count_ == 0) {
            ++stats_.overflow;
            return false;
        }
        const std::uint32_t s = free_[--free_count_];
        slots_[s] = {at, next_order_++, from, to, static_cast<std::uint16_t>(head.size() + body.size())};
        auto p = payload(s);
        std::ranges::copy(head, p.begin());
        std::ranges::copy(body, p.begin() + static_cast<std::ptrdiff_t>(head.size()));
        (void)heap_.push(s);
        return true;
    }

    inline result<void> send(std::uint16_t from, const address &to, std::span<const std::byte> head,
                      std::span<const std::byte> body) noexcept {
        const std::size_t size = head.size() + body.size();
        // Like a UDP socket: an oversized datagram is an error the sender sees.
        if (size > slot_bytes)
            return std::unexpected(error::datagram_too_large);
        ++stats_.sent;
        if (to.family != address_family::bus || to.port >= attached_) {
            ++stats_.unroutable;
            return {};
        }
        const std::uint16_t dst = to.port;
        auto &l = link(from, dst);
        const auto &p = l.profile;
        if (partitioned(from, dst)) {
            ++stats_.partition_drops;
            return {};
        }
        if (size > p.mtu) {
            ++stats_.mtu_drops;
            return {};
        }
        // Gilbert-Elliott transition first, then the loss decision for the current state.
        if (l.bad ? chance(p.burst_exit_ppm) : chance(p.burst_enter_ppm))
            l.bad = !l.bad;
        if (chance(l.bad ? p.burst_loss_ppm : p.loss_ppm)) {
            ++stats_.lost;
            return {};
        }
        usec at = now_;
        if (p.bytes_per_second != 0) {
            const usec start = std::max(now_, l.busy_until);
            const std::uint64_t queued_bytes = (start - now_).count() * p.bytes_per_second / 1'000'000u;
            if (queued_bytes + size > p.queue_bytes) {
                ++stats_.queue_drops;
                return {};
            }
            l.busy_until = start + usec{(size * 1'000'000u + p.bytes_per_second - 1) / p.bytes_per_second};
            at = l.busy_until;
        }
        at += p.latency + usec{up_to(p.jitter.count())};
        if (chance(p.reorder_ppm))
            at += p.reorder_delay;
        if (!enqueue(from, dst, at, head, body))
            return {};
        if (chance(p.duplicate_ppm) && enqueue(from, dst, at + usec{1 + up_to(p.jitter.count())}, head, body))
            ++stats_.duplicated;
        return {};
    }

    // Moves every delivery due by now() into its node's inbox, in (time, order) order.
    inline void release_due() noexcept {
        while (!heap_.empty() && slots_[heap_.top()].deliver_at <= now_) {
            const std::uint32_t s = heap_.pop();
            const auto &meta = slots_[s];
            const std::array<std::uint64_t, 2> head{meta.deliver_at.count(),
                                                    std::uint64_t{meta.from} << 16 | meta.to};
            trace_ = hoshino::crc::crc32c(std::bit_cast<std::array<std::byte, 16>>(head), trace_);
            trace_ = hoshino::crc::crc32c(payload_.window(std::size_t{s} * slot_bytes, meta.size), trace_);
            auto &box = inboxes_[meta.to];
            inbox_ring_[std::size_t{meta.to} * config_.capacity + (box.head + box.count) % config_.capacity] = s;
            ++box.count;
        }
    }

    template <class F> std::size_t receive(std::uint16_t node, F &sink, std::size_t max) noexcept {
        release_due();
        auto &box = inboxes_[node];
        std::size_t n = 0;
        while (n < max && box.count != 0) {
            const std::uint32_t s = inbox_ring_[std::size_t{node} * config_.capacity + box.head];
            box.head = (box.head + 1) % config_.capacity;
            --box.count;
            const auto &meta = slots_[s];
            ++stats_.delivered;
            sink(datagram_view{address::bus_node(meta.from), payload_.window(std::size_t{s} * slot_bytes, meta.size)});
            free_[free_count_++] = s;
            ++n;
        }
        return n;
    }

    bus_config config_;
    hoshino::rng rng_;
    detail::fixed_array<link_state> links_;
    detail::fixed_array<slot> slots_;
    detail::fixed_array<std::byte> payload_;
    heap_type heap_;
    detail::fixed_array<std::uint32_t> free_;
    std::size_t free_count_ = 0;
    detail::fixed_array<inbox> inboxes_;
    detail::fixed_array<std::uint32_t> inbox_ring_;
    std::inplace_vector<partition_window, 32> partitions_;
    std::uint16_t attached_ = 0;
    std::uint64_t next_order_ = 0;
    usec now_{0};
    std::uint32_t trace_ = 0;
    bus_stats stats_{};
};

inline result<void> bus_endpoint::send(const address &to, std::span<const std::byte> head,
                                       std::span<const std::byte> body) noexcept {
    return bus_.get().send(node_, to, head, body);
}
template <class F> std::size_t bus_endpoint::receive(F &&sink, std::size_t max) noexcept {
    return bus_.get().receive(node_, sink, max);
}

static_assert(datagram_endpoint<bus_endpoint>);
}
