export module mojo.video;
import std;
import hoshino;
import norma;
import norma.mpeg2;
import mojo.assets;

export namespace mojo::video {
using namespace norma;
struct movie {
    std::vector<std::byte> stream;
    std::vector<std::int16_t> pcm;
    unsigned rate{}, expected{};
};
// Only the two reviewed PSS movies (norma::mpeg2::demux) with stereo SShd PCM in 512-byte blocks.
inline result<movie> open(assets::DiscAssetSource &src, unsigned id) {
    auto rec = src.lookup(id)??;
    auto raw = src.read(rec)??;
    auto bad = [](unsigned pos) { return fail(error_code::invalid_header, operation::decode, pos); };
    struct header {
        [[=hoshino::at{4}]] unsigned start;
        unsigned end;
    };
    if (raw.size() < 2048 || raw.size() > 4 * 1024 * 1024)
        return bad(4);
    auto [start, end] = norma::cursor(raw).record<header>()??;
    if (start != 2048)
        return bad(4);
    if (end > raw.size() - 2048 || end < 4)
        return bad(8);
    auto streams = mpeg2::demux(std::span(raw).subspan(2048, end))??;
    auto sound = mpeg2::parse_sshd(streams.audio)??;
    if (sound.channels != 2 || sound.interleave != 512)
        return bad(16);
    movie m;
    m.stream = std::move(streams.video);
    m.rate = sound.rate;
    if (m.rate != (id == 3800 ? 44100u : 48000u))
        return bad(12);
    m.expected = id == 3800 ? 348 : 270;
    mpeg2::interleave_pcm(sound, m.pcm);
    return m;
}
enum class signal { next, skip, failed };
// Decodes with norma::mpeg2 and hands each frame to `display` as 640x448 RGBA. The movies are
// interlaced, so chroma is upsampled within each field (see norma::mpeg2::kernels::to_rgba).
struct decoder {
    std::vector<std::byte> rgba = std::vector<std::byte>(640 * 448 * 4);
    signal run(const auto &m, auto &&display) {
        if (m.expected > 600 || !m.expected)
            return signal::failed;
        auto video = mpeg2::decoder::open(640, 448);
        if (!video)
            return signal::failed;
        video->feed(m.stream);
        for (unsigned count = 0;;) {
            auto picture = video->next();
            if (!picture)
                return signal::failed;
            if (!*picture)
                return count == m.expected ? signal::next : signal::failed;
            if (count >= m.expected || !mpeg2::to_rgba(**picture, rgba))
                return signal::failed;
            auto state = display(count++, std::span<const std::byte>(rgba));
            if (state != signal::next)
                return state;
        }
    }
};
}
