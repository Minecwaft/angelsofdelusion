// expect-error: parallel systems cannot share one command buffer
import std;
import reisa;
import hoshino;
struct Position { int x; };
using W = reisa::world<reisa::schema<Position>>;
void unsafe(hoshino::executor &, reisa::command_buffer<W> &) {}
using Tick = reisa::schedule<W, ^^unsafe>;
int main() { return Tick::wave_count == 0; }
