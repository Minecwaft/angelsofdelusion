// expect-error: hoshino::pure
import std;
import sunna;

struct [[=sunna::wire{}]] packet { unsigned value; };
struct image { [[=sunna::replicated]] unsigned value; };
struct game {
    static constexpr auto disclosure = ::sunna::input_disclosure::shared;
    using input =packet;
    using state=image;
    static void step(image &, std::span<const packet>, sunna::tick) noexcept {}
};
struct impure {
    sunna::result<void> run(image &s, image &, sunna::tick, sunna::tick, auto) noexcept {
        static unsigned calls{};
        s.value=++calls;
        return {};
    }
};
using client=sunna::client_session<game,sunna::host<sunna::bus_endpoint>,impure>;
void exercise(client &c) {
    c.update(sunna::usec{},[](const auto &) noexcept {});
}
int main() {}
