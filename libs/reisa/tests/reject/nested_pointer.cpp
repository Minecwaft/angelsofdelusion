// expect-error: a component cannot hold pointers or references
import std;
import reisa;
struct Nested { int *p; }; struct T { Nested n[2]; };
using W = reisa::world<reisa::schema<T>>;
void test(W &w) { (void)w; }
int main() { return W::open().has_value() ? 0 : 1; }
