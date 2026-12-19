export module reisa:singleton;
import std;
import :core;

export namespace reisa {
template <class T> struct singleton_store {
    using component_type = T;
    T value{};
    template <class V> inline void visit_state(this auto &self, V &v) { v.state(self.value); } // :snapshot
};
}
