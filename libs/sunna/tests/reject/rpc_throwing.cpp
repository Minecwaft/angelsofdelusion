// expect-error: sunna::rpc: a handler must be noexcept
import sunna;
namespace proto {
struct state {};
[[=sunna::rpc{.delivery = sunna::proto::delivery::reliable_ordered}]] void may_throw(state &, int) {}
}
int main() { return sunna::rpc_fingerprint<^^proto, proto::state> != 0; }
