// expect-error: sunna::rpc: select delivery explicitly
import sunna;
namespace proto {
struct state {};
[[=sunna::rpc{}]] void command(state &, int) noexcept {}
}
int main() { return sunna::rpc_fingerprint<^^proto, proto::state> != 0; }
