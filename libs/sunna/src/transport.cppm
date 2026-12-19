export module sunna:transport;
import std;
import :api;
import :address;
import :wire;

export namespace sunna {
// A received datagram, valid only for the duration of the receive callback.
struct datagram_view {
    address from;
    std::span<const std::byte> bytes;
};

// The receive callback: void(const datagram_view&) noexcept.
template <class F>
concept datagram_sink = std::is_nothrow_invocable_v<F &, const datagram_view &>;

template <class E>
concept datagram_endpoint = requires(E &e, const E &ce, const address &to, std::span<const std::byte> part,
                                     void (*sink)(const datagram_view &) noexcept, std::size_t max) {
    { ce.local_address() } noexcept -> std::same_as<address>;
    // Sends one datagram made of two parts (header and body) without copying them together.
    // Delivery is not guaranteed even when this succeeds.
    { e.send(to, part, part) } noexcept -> std::same_as<result<void>>;
    // Submits queued sends (RIO commits deferred sends here; the bus has nothing to do).
    { e.flush() } noexcept -> std::same_as<result<void>>;
    { e.receive(sink, max) } noexcept -> std::same_as<std::size_t>;
};

class null_endpoint {
public:
    address local_address() const noexcept { return {}; }
    result<void> send(const address &, std::span<const std::byte>, std::span<const std::byte>) noexcept { return {}; }
    result<void> flush() noexcept { return {}; }
    template <class F> std::size_t receive(F &&, std::size_t) noexcept { return 0; }
};
static_assert(datagram_endpoint<null_endpoint>);

// Forward only to provisioned addresses. The relay never sees session keys.
template<datagram_endpoint E> class pair_relay {
    E io_;
    address a_,b_;
    pair_relay(E e,address a,address b):io_(std::move(e)),a_(a),b_(b){}
public:
    static result<pair_relay> open(E e,address a,address b) noexcept {
        if(a==b || a==e.local_address() || b==e.local_address() ||
           a.family==address_family::none || b.family==address_family::none)
            return std::unexpected(error::invalid_argument);
        return pair_relay(std::move(e),a,b);
    }
    address local_address() const noexcept { return io_.local_address(); }
    struct counts { unsigned forwarded{},dropped{}; };
    result<counts> service(unsigned budget) noexcept {
        counts stats{};
        io_.receive([&](const datagram_view& packet) noexcept {
            if((packet.from!=a_ && packet.from!=b_) || packet.bytes.size()<sizeof(proto::datagram_header) ||
               packet.bytes.size()>proto::max_datagram) {
                ++stats.dropped;
                return;
            }
            auto n=sizeof(proto::datagram_header);
            if(io_.send(packet.from==a_ ? b_ : a_,packet.bytes.first(n),packet.bytes.subspan(n)))
                ++stats.forwarded;
            else ++stats.dropped;
        },budget);
        io_.flush()??;
        return stats;
    }
};
}
