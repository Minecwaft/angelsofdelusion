// expect-error: included type outside the world schema
import std;
import reisa;
import reisa.sunna;
import sunna;
struct [[=reisa::replicated{}]] Pos { int x; };
struct [[=reisa::resource{}]] Weather { int wind; };
using World = reisa::world<reisa::schema<Pos, Weather, reisa::capacity<64>>>;
struct sim {
    static constexpr auto disclosure = ::sunna::input_disclosure::shared;
    using input = unsigned;
    static void step(World &, std::span<const input>, sunna::tick) noexcept {}
};
using game = reisa::replicated_game<World, sim,reisa::local_only<>,reisa::reconstructed<>,reisa::replicate<Weather,int>>;
int main() { return sizeof(game::state) == 0; }
