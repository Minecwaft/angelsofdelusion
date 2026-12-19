// expect-error: sunna::game: step must be pure
// A replicated simulation that writes static storage: sunna's purity proof refuses the game.
import std;
import reisa;
import reisa.sunna;
import sunna;
struct [[=reisa::replicated{}]] Pos {
    std::int32_t x, y;
};
using World = reisa::world<reisa::schema<Pos, reisa::capacity<64>>>;
struct [[=sunna::wire{}]] pad {
    std::uint32_t bits;
};
std::uint32_t steps_seen = 0;
struct sim {
    static constexpr auto disclosure = ::sunna::input_disclosure::shared;
    using input = pad;
    static void step(World &, std::span<const pad>, sunna::tick) noexcept { ++steps_seen; }
};
using game = reisa::replicated_game<World, sim>;
using host_t = sunna::host<sunna::bus_endpoint>;
int main() { return sizeof(sunna::server_session<game, host_t>) == 0; }
