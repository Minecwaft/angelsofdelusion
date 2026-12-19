// expect-error: sunna::rpc: opcode collision with first
import sunna;
namespace proto {
struct state {};
[[=sunna::rpc{.delivery = sunna::proto::delivery::reliable_ordered, .id = 7}]] void first(state &, int) noexcept {}
[[=sunna::rpc{.delivery = sunna::proto::delivery::reliable_ordered, .id = 7}]] void second(state &, int) noexcept {}
}
int main() { return sunna::rpc_fingerprint<^^proto, proto::state> != 0; }
