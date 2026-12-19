// expect-error: pointers and references cannot cross the wire
import sunna;
struct [[=sunna::wire{}]] with_pointer {
    const int *p;
};
int main() { return sizeof(with_pointer); }
