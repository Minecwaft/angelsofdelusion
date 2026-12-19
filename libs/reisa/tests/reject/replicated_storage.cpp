// expect-error: a replicated component uses table or sparse_set storage
// A replicated component on a backend without a fixed layout.
import std;
import reisa;
struct [[=reisa::replicated{}, =reisa::rare{}]] Boss {
    std::uint32_t phase;
};
using World = reisa::world<reisa::schema<Boss>>;
int main() { return World::open().has_value() ? 0 : 1; }
