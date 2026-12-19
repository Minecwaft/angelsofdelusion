export module mojo.reference;
import std;
import hoshino;
export import mojo.input;

export namespace mojo::reference {
enum class error { header, length, alignment, capacity };
template <class T> using result = hoshino::result<T, error>;
using sample = std::array<std::uint8_t, 18>;
struct run {
    unsigned tick, length;
    sample data;
};
constexpr unsigned max_ticks = 60 * 60 * 20;
constexpr input_packet packet(sample data, unsigned prior) noexcept {
    // Preserve wire button order. Present the left stick first in Mojo.
    unsigned b = (data[0] | unsigned(data[1]) << 8) ^ 65535;
    return {b, b & ~prior, prior & ~b, {data[4], data[5], data[2], data[3]}};
}
// Tick zero is the state before the first update. The first packet advances it to tick one.
struct replay {
    std::span<const run> runs;
    unsigned next{}, prior{};
    result<input_packet> take(unsigned tick) noexcept {
        if (runs.empty() || tick != next + 1 || tick > max_ticks)
            return std::unexpected(error::alignment);
        auto &r = runs.front();
        if (!r.length || r.tick > next || r.length > max_ticks - r.tick || next - r.tick >= r.length)
            return std::unexpected(error::length);
        auto p = packet(r.data, prior);
        prior = p.held;
        if (++next == r.tick + r.length)
            runs = runs.subspan(1);
        return p;
    }
};
inline result<std::vector<run>> convert(std::span<const std::byte> movie, std::span<const unsigned> frames) {
    constexpr unsigned header = 570, stride = 36;
    if (movie.size() < header || movie[0] != std::byte{1} || movie[569] > std::byte{1})
        return std::unexpected(error::header);
    unsigned count{};
    std::memcpy(&count, movie.data() + 561, 4);
    // A re-recording can leave whole frames past its logical end.
    if (!count || (movie.size() - header) % stride || count > (movie.size() - header) / stride)
        return std::unexpected(error::length);
    if (frames.empty() || frames.size() > max_ticks)
        return std::unexpected(error::capacity);
    std::vector<run> runs;
    for (unsigned i = 0; i < frames.size(); ++i) {
        unsigned frame = frames[i];
        if (frame >= count || (i && frame <= frames[i - 1]))
            return std::unexpected(error::alignment);
        sample data{};
        std::memcpy(data.data(), movie.data() + header + std::size_t(frame) * stride, data.size());
        if (runs.empty() || runs.back().data != data)
            runs.push_back({i, 1, data});
        else
            ++runs.back().length;
    }
    return runs;
}
inline result<std::vector<unsigned>> frame_map(std::string_view text) {
    std::vector<unsigned> frames;
    constexpr auto ws = " \t\r\n";
    while (true) {
        auto start = text.find_first_not_of(ws);
        if (start == text.npos)
            break;
        text.remove_prefix(start);
        auto part = text.substr(0, text.find_first_of(ws));
        unsigned n{};
        auto end = part.data() + part.size();
        auto read = std::from_chars(part.data(), end, n);
        if (read.ec != std::errc{} || read.ptr != end)
            return std::unexpected(error::alignment);
        if (frames.size() >= max_ticks)
            return std::unexpected(error::capacity);
        frames.push_back(n);
        text.remove_prefix(part.size());
    }
    if (frames.empty())
        return std::unexpected(error::alignment);
    return frames;
}
}
