// expect-error: writes a component through a column view without a write<T> term
// A system whose effects exceed its terms: it writes Position through a read<Position> view.
import std;
import reisa;
struct Position {
    float x, y, z;
};
using World = reisa::world<reisa::schema<Position>>;
void sneaky(reisa::query<World, reisa::read<Position>> q) {
    q.each_chunk([](auto p, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i)
            const_cast<float &>(p.x[i]) = 0.0f;
    });
}
using Tick = reisa::schedule<World, ^^sneaky>;
int main() { return Tick::wave_count == 0; }
