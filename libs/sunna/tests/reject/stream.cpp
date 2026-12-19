// expect-error: required updates must be reliable
import sunna;
using unsafe = sunna::stream_policy<sunna::trigger::changed, sunna::delivery::replaceable, sunna::retention::required>;
int main() { return sizeof(unsafe); }
