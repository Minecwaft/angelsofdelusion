// expect-error: a component cannot have padding bytes
import std;
import reisa;
struct Nested { char c; int n; }; struct T { Nested n; };
using W = reisa::world<reisa::schema<T>>;
void test(W &w) { (void)w; }
int main() { return W::open().has_value() ? 0 : 1; }
