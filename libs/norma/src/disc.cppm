export module norma:disc;
import std;
import hoshino;
import :source;
import :limits;
import :error;
import :binary;
import :cue;

export namespace norma {
struct [[=hoshino::packed{16, 8}]] lba_range {
    unsigned lba, within_sector;
    size length;
    constexpr byte_range logical() const noexcept { return {size(lba) * block_size + within_sector, length}; }
};
static_assert(sizeof(lba_range) == 16 && alignof(lba_range) <= 16);
inline result<lba_range> to_lba(byte_range r) noexcept {
    if (r.begin / block_size > ~0u || !r.fits(~size{}))
        return fail(error_code::integer_overflow, operation::sector, r.begin);
    return lba_range{unsigned(r.begin / block_size), unsigned(r.begin % block_size), r.length};
}
struct track_info {
    layout mode;
    unsigned stride, payload;
    size first, sectors;
};
namespace detail {
enum class sector_status { ok, invalid, form2 };
[[=hoshino::pure]] constexpr sector_status check_sector(bytes sector, layout mode) noexcept {
    using enum sector_status;
    if (sector.size() != 2352 || sector[0] != std::byte{} || sector[11] != std::byte{} ||
        sector[15] != std::byte(mode == layout::mode1 ? 1 : 2))
        return invalid;
    for (unsigned i = 1; i <= 10; ++i)
        if (sector[i] != std::byte{255})
            return invalid;
    if (mode == layout::mode2) {
        for (unsigned i = 16; i < 20; ++i)
            if (sector[i] != sector[i + 4])
                return invalid;
        if ((sector[18] & std::byte{32}) != std::byte{})
            return form2;
    }
    return ok;
}
// Only the source read may call the OS. Both single-sector and gathered reads
// use the same checked copy and report the exact physical offset on failure.
[[=hoshino::hot]] inline result<void> copy_sector(bytes sector, const track_info &info,
                                                 offset start, offset &at, buffer &out) noexcept
    pre(sector.size() == 2352 && info.payload + block_size <= sector.size() && start <= at) {
    auto status = check_sector(sector, info.mode);
    if (status != sector_status::ok) {
        const bool form = status == sector_status::form2;
        const auto lba = at / block_size;
        auto bad = fail(form ? error_code::unsupported_feature : error_code::invalid_sector,
                        operation::sector, (info.first + lba) * 2352 + (form ? 18 : 0), 0, 0, unsigned(lba));
        bad.error().completed = at - start;
        return bad;
    }
    const auto within = at % block_size;
    const auto n = std::min<size>(out.size(), block_size - within);
    std::memcpy(out.data(), sector.data() + info.payload + within, n);
    out = out.subspan(n);
    at += n;
    return {};
}
// A direct read has one stack sector.
template<std::size_t N>
inline result<void> read_sectors(const source &raw,const track_info &info,offset at,buffer out,
                                 std::span<std::byte,N> staging,reader_stats *stats) noexcept {
    constexpr bool gather=N==std::dynamic_extent;
    const auto start=at;
    while (!out.empty()) {
        size count=1;
        if constexpr(gather)
            count=std::min<size>(staging.size()/2352,1+(at%block_size+out.size()-1)/block_size);
        auto chunk=staging.first(count*2352);
        reader_stats physical;
        auto loaded=raw.read_exact((info.first+at/block_size)*2352,chunk,gather && stats?&physical:nullptr);
        if (gather && stats) {
            stats->read_calls+=physical.read_calls;
            stats->physical_bytes+=physical.physical_bytes;
        }
        if (!loaded) {
            auto e=loaded.error();
            e.completed=at-start;
            return std::unexpected(e);
        }
        if (!stats) {
        } else if constexpr(gather) stats->scratch_peak=std::max<size>(stats->scratch_peak,chunk.size());
        else stats->physical_bytes+=chunk.size();
        for(size i=0;i<count;++i) {
            if(stats) ++stats->sectors_visited;
            copy_sector(chunk.subspan(i*2352,2352),info,start,at,out)??;
        }
    }
    if (gather && stats) stats->logical_bytes+=at-start;
    return {};
}
struct sectors final : backend {
    source raw;
    track_info info;
    result<void> read(offset at, buffer out, reader_stats *stats) const noexcept override {
        std::array<std::byte, 2352> sector;
        return read_sectors(raw,info,at,out,std::span(sector),stats);
    }
};
}
class disc {
    source physical_, logical_;
    track_info info_{};
    unsigned token_ = detail::generation();

  public:
    static result<disc> from(source raw, layout mode = layout::cooked, size first = 0, trace log = {}) {
        unsigned stride = mode == layout::cooked ? 2048 : 2352;
        if (mode > layout::mode2 || raw.length() % stride || first >= raw.length() / stride)
            return fail(error_code::invalid_sector, operation::sector, 0, stride, raw.length());
        disc d;
        d.physical_ = raw;
        d.info_ = {mode, stride,
                   mode == layout::mode2   ? 24u
                   : mode == layout::mode1 ? 16u
                                           : 0u,
                   first, raw.length() / stride - first};
        size length = d.info_.sectors * block_size;
        if (mode == layout::cooked)
            d.logical_ = raw.subrange({first * stride, length})??;
        else {
            auto map = std::make_shared<detail::sectors>();
            map->raw = raw;
            map->info = d.info_;
            d.logical_ = source(map, length);
        }
        log.on_trace({event_kind::selected, length});
        return d;
    }
    static result<disc> open(const path &p, limits lim = {}, trace log = {}) {
        auto ext = p.extension().wstring();
        for (auto &c : ext)
            if (c >= L'a' && c <= L'z')
                c -= 32;
        auto raw = open_file(p, lim, log)??;
        if (ext == L".ISO")
            return from(raw, layout::cooked, 0, log);
        if (ext != L".CUE")
            return fail(error_code::unsupported_format, operation::open);
        auto text = raw.materialize(lim.cue_bytes)??;
        auto track = cue::parse(text_view(text), lim)??;
        auto bin = detail::open_relative(p, track.filename, lim, log)??;
        return from(bin, track.mode, track.index, log);
    }
    result<source> open_lba(lba_range r) const noexcept {
        if (r.within_sector >= block_size)
            return fail(error_code::invalid_argument, operation::sector, r.within_sector);
        return logical_.subrange(r.logical());
    }
    result<void> read_lba(lba_range r, buffer dest, reader_stats *stats = nullptr) const noexcept {
        if (r.length != dest.size())
            return fail(error_code::invalid_argument, operation::sector, 0, r.length, dest.size());
        auto region = open_lba(r)??;
        return region.read_exact(0, dest, stats);
    }
    result<void> gather(offset at, buffer dst, buffer staging, reader_stats &stats) const noexcept {
        if (info_.mode == layout::cooked)
            return read_logical(at, dst, &stats);
        if (!byte_range{at, dst.size()}.fits(logical_.length()))
            return fail(error_code::out_of_bounds, operation::read, at);
        if (staging.size() < 2352)
            return fail(error_code::insufficient_buffer, operation::sector);
        return detail::read_sectors(physical_,info_,at,dst,staging,&stats);
    }
    unsigned token() const noexcept { return token_; }
    track_info describe() const noexcept { return info_; }
    source physical() const noexcept { return physical_; }
    source logical() const noexcept { return logical_; }
    result<void> read_logical(offset pos, buffer dst, reader_stats *stats = nullptr) const noexcept {
        return logical_.read_exact(pos, dst, stats);
    }
};
}
