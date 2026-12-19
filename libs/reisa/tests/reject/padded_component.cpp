// expect-error: a component cannot have padding bytes
// A component with padding bytes: hashes and deltas would read indeterminate bytes.
import std;
import reisa;
struct Padded {
    std::uint8_t a;
    std::uint32_t b;
};
using World = reisa::world<reisa::schema<Padded>>;
int main() { return World::open().has_value() ? 0 : 1; }
