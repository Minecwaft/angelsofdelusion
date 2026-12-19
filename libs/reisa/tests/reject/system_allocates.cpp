// expect-error: a system must not allocate or do I/O
// A system that allocates: the 60 Hz tick is zero-allocation.
import std;
import reisa;
struct Position {
    float x, y, z;
};
using World = reisa::world<reisa::schema<Position>>;
void leaky(reisa::query<World, reisa::read<Position>> q) {
    q.each([](const Position &p) {
        auto *copy = new Position(p);
        delete copy;
    });
}
using Tick = reisa::schedule<World, ^^leaky>;
int main() { return Tick::wave_count == 0; }
