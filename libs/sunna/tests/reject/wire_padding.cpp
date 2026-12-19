// expect-error: has padding bytes
import sunna;
struct [[=sunna::wire{}]] padded {
    std::uint8_t a;
    std::uint32_t b; // three padding bytes before b
};
int main() { return sizeof(padded); }
