// expect-error: bool has invalid bit patterns
import sunna;
struct [[=sunna::wire{}]] with_bool {
    bool on;
    std::uint8_t reserved[7];
};
int main() { return sizeof(with_bool); }
