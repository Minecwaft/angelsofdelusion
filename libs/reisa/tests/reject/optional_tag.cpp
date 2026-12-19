// expect-error: empty tags require
import std;
import reisa;
struct T {};
using W = reisa::world<reisa::schema<T>>;
void test(W &w) { (void)w.query<reisa::optional<reisa::read<T>>>(); }
int main() { return W::open().has_value() ? 0 : 1; }
