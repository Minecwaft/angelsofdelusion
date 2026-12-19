// expect-error: a trace sink operation must not allocate
import std;
import sunna;
struct leaky {
    std::vector<sunna::trace_event> events;
    void on_trace(const sunna::trace_event &e) noexcept { events.push_back(e); }
};
int main() {
    leaky sink;
    return static_cast<bool>(sunna::trace_ref::bind(sink)) ? 0 : 1;
}
