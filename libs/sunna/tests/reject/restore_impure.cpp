// expect-error: sunna::game: restore must be pure
import std;
import sunna;
struct world {
    [[=sunna::replicated]] unsigned value;
};
struct impure {
    using state = world;
    static constexpr auto disclosure = ::sunna::input_disclosure::shared;
    using input = unsigned;
    static sunna::result<void> step(state &, std::span<const input>, sunna::tick) noexcept { return {}; }
    static sunna::result<void> restore(state &s, sunna::tick) noexcept {
        static unsigned calls = 0;
        s.value = ++calls;
        return {};
    }
};
using client = sunna::client_session<impure, sunna::host<sunna::bus_endpoint>>;
int main() { return sizeof(client) == 0; }
