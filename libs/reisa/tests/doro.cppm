export module reisa_tests.doro;
import std;
import madi;
import reisa;
import doro;

export namespace reisa_tests::doro_trace {
[[=madi::Suite{"tooling", "doro::trace binds reisa events"}]] void doro_binding() {
    // Binding compiles only if doro's sink renders reisa::trace_event and passes bind()'s proof;
    // nothing is emitted here (the program owns doro's session).
    madi::EXPECT!(static_cast<bool>(doro::trace<reisa::trace_event>()));
}
}
