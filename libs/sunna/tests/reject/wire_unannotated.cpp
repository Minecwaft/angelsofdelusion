// expect-error: is not a [[=sunna::wire]] type
import sunna;
struct plain {
    std::uint32_t x;
};
struct [[=sunna::wire{}]] outer {
    plain inner;
};
int main() { return sizeof(outer); }
