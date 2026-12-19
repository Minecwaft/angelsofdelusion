// expect-error: does not satisfy reisa::storage_backend
// A user backend that does not satisfy reisa::storage_backend.
import std;
import reisa;
template <class T> struct not_a_store {
    using component_type = T;
};
struct [[=reisa::backend{^^not_a_store}]] Grid {
    std::uint32_t cell;
};
using World = reisa::world<reisa::schema<Grid>>;
int main() { return World::open().has_value() ? 0 : 1; }
