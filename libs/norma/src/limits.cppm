export module norma:limits;
import std;
export namespace norma {
using offset = std::uint64_t;
using size = std::uint64_t;
struct limits {
    size source_bytes = 16ull << 30;
    unsigned cue_bytes = 65536, line_bytes = 4096, config_bytes = 65536;
    unsigned depth = 64, records = 262144, names = 16 << 20, metadata = 64 << 20;
    unsigned archive_records = 262144, pictures = 4096, headers = 65535;
    size expansion = 256ull << 20;
    bool sibling_track{}; // CUE may only name a track directly alongside it.
};
inline constexpr unsigned block_size = 2048, scratch_size = 256 << 10;
}
