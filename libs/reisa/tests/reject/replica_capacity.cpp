// expect-error: the schema must name reisa::capacity<N>
// reisa.sunna without capacity<N>: the image would be 2^20 slots wide.
import std;
import reisa;
import reisa.sunna;
import sunna;
struct [[=reisa::replicated{}]] Pos {
    std::int32_t x, y;
};
using World = reisa::world<reisa::schema<Pos>>;
struct [[=sunna::wire{}]] pad {
    std::uint32_t bits;
};
struct sim {
    static constexpr auto disclosure = ::sunna::input_disclosure::shared;
    using input = pad;
    static void step(World &, std::span<const pad>, sunna::tick) noexcept {}
};
using game = reisa::replicated_game<World, sim>;
int main() { return sizeof(game::state) == 0; }
