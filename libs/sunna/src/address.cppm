export module sunna:address;
import std;
import :api;
import :wire;

export namespace sunna {
enum class address_family : std::uint8_t { none = 0, bus = 1, ipv4 = 4, ipv6 = 6 };

struct [[=sunna::wire{}]] address {
    std::array<std::uint8_t, 16> ip{}; // ipv4 uses the first four bytes; bus is all zero
    std::uint16_t port = 0;            // host byte order; the bus node index for bus addresses
    address_family family = address_family::none;
    std::uint8_t reserved = 0;

    static constexpr address any_v6(std::uint16_t port) noexcept {
        return {.port=port,.family=address_family::ipv6};
    }
    static constexpr address loopback_v6(std::uint16_t port) noexcept {
        auto a=any_v6(port);a.ip[15]=1;return a;
    }
    static constexpr address ipv4(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d,
                                  std::uint16_t port) noexcept {
        address r;
        r.ip[0] = a;
        r.ip[1] = b;
        r.ip[2] = c;
        r.ip[3] = d;
        r.port = port;
        r.family = address_family::ipv4;
        return r;
    }
    static constexpr address loopback_v4(std::uint16_t port) noexcept { return ipv4(127, 0, 0, 1, port); }
    static constexpr address any_v4(std::uint16_t port) noexcept { return ipv4(0, 0, 0, 0, port); }
    static constexpr address bus_node(std::uint16_t node) noexcept {
        address r;
        r.port = node;
        r.family = address_family::bus;
        return r;
    }

    constexpr bool operator==(const address &) const noexcept = default;

    // Canonical bytes for hashing and MACs (padding-free, so the object bytes are exact).
    constexpr std::array<std::byte, 20> key() const noexcept { return std::bit_cast<std::array<std::byte, 20>>(*this); }
};
static_assert(sizeof(address) == 20);
}
