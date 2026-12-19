// expect-error: a component cannot hold pointers or references
// A component holding a pointer: its bytes are not its value on another machine or after restore.
import std;
import reisa;
struct Owner {
    float *target;
};
using World = reisa::world<reisa::schema<Owner>>;
int main() { return World::open().has_value() ? 0 : 1; }
