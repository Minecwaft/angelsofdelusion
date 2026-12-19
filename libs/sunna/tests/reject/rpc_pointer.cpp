// expect-error: sunna::rpc payload: pointers and references cannot cross the wire
import sunna;
namespace proto {
struct state {};
[[=sunna::rpc{}]] void bad(state &, const int *) noexcept {}
}
int main() { return sunna::rpc_fingerprint<^^proto, proto::state> != 0; }
