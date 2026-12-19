// expect-error: sunna::game: step must be pure
import std;
import sunna;
struct [[=sunna::wire{}]] in_t {
    std::int32_t x;
};
struct world {
    [[=sunna::replicated]] std::int32_t v = 0;
};
struct impure {
    using state = world;
    static constexpr auto disclosure = ::sunna::input_disclosure::shared;
    using input = in_t;
    static void step(world &w, std::span<const in_t>, sunna::tick) noexcept {
        static int calls = 0;
        w.v += ++calls;
    }
};
using server = sunna::server_session<impure, sunna::host<sunna::bus_endpoint>>;
int main() { return sizeof(server) == 0; }
