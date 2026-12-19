export module sunna:rio;
import std;
import hoshino;
import :api;
import :wire;
import :address;
import :transport;

namespace sunna::detail {
constexpr auto address_lookup = [] {
    using C = std::meta::effect_class;
    return std::meta::effects::performs{C::io | C::blocking | C::allocate | C::deallocate |
                                         C::static_read | C::static_write | C::nondeterministic};
}();
}

export namespace sunna {
// A preferred, non-link-local IPv6 unicast address for direct invitations.
[[=detail::address_lookup]]
result<address> local_ipv6(std::uint16_t port) noexcept;
// Cold worker setup with a live RIO endpoint owning Winsock startup.
[[=detail::address_lookup]]
result<address> resolve_ipv4([[=std::meta::effects::reads]] const wchar_t *name, std::uint16_t port) noexcept;
[[=detail::address_lookup]]
address lan_ipv4(address destination, std::uint16_t bound_port) noexcept;
struct rio_config {
    address bind = address::any_v4(0);    // port 0: the system picks one (local_address() says which)
    [[=hoshino::bound{16,65536}]] std::uint32_t receive_slots = 1024;   // posted receives; each slot is 1280 bytes of registered memory
    [[=hoshino::bound{16,65536}]] std::uint32_t send_slots = 1024;      // in-flight sends
    std::uint32_t socket_buffer_bytes = 4u << 20;
    bool large_pages = false;
};
constexpr result<void> validate(const rio_config &c) noexcept {
    const bool ip = c.bind.family == address_family::ipv4 || c.bind.family == address_family::ipv6;
    if (!ip || !hoshino::validate(c))
        return std::unexpected(error::invalid_argument);
    return {};
}

struct rio_stats {
    std::uint64_t sent = 0;           // send completions with success status
    std::uint64_t send_errors = 0;    // send completions with failure status
    std::uint64_t send_full = 0;      // send() found no free slot (error::backpressure)
    std::uint64_t received = 0;
    std::uint64_t receive_errors = 0; // receive completions with failure status (the slot is reposted)
    std::uint64_t repost_errors = 0;  // RIOReceiveEx refused a repost (the slot is lost)
    std::uint64_t segmented = 0;      // datagrams sent inside segmented (offloaded) sends
    std::uint64_t commits = 0;        // send commits (system transitions on the send side)
    std::uint64_t dequeues = 0;       // receive-queue polls
    bool large_pages = false;
};
}

namespace sunna::detail {
struct rio_state; // runtime.cpp
struct rio_release {
    void operator()(rio_state *) const noexcept;
};
// The received datagrams of one poll (at most `max`), valid until rio_give_back.
[[=std::meta::effects::trusted, =std::meta::effects::performs{std::meta::effect_class::io}]]
std::span<const datagram_view> rio_take(rio_state &, std::size_t max) noexcept;
[[=std::meta::effects::trusted, =std::meta::effects::performs{std::meta::effect_class::io}]]
void rio_give_back(rio_state &) noexcept;
}

export namespace sunna {
class rio_endpoint {
public:
    static result<rio_endpoint> open(const rio_config &config = {}) noexcept;

    inline address local_address() const noexcept { return local_; }

    // Queues one datagram (deferred: nothing reaches the system until flush()).
    [[=std::meta::effects::trusted, =std::meta::effects::performs{std::meta::effect_class::io}]]
    result<void> send(const address &to, std::span<const std::byte> head, std::span<const std::byte> body) noexcept;
    [[=std::meta::effects::trusted, =std::meta::effects::performs{std::meta::effect_class::io}]]
    result<void> flush() noexcept;

    template <datagram_sink S> inline std::size_t receive(S &&sink, std::size_t max) noexcept {
        const auto batch = detail::rio_take(*state_, max);
        for (const auto &d : batch)
            sink(d);
        detail::rio_give_back(*state_);
        return batch.size();
    }

    rio_stats stats() const noexcept;

private:
    rio_endpoint() = default;
    std::unique_ptr<detail::rio_state, detail::rio_release> state_;
    address local_{};
};
}
