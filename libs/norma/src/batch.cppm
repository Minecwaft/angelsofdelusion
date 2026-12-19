export module norma:batch;
import std;
import hoshino;
import :limits;
import :error;
import :binary;
import :source;
import :disc;
import :iso9660;

export namespace norma {
enum class batch_policy { request_order, lba_order, coalesced };
struct read_request {
    file_id file;
    size offset, length, destination_offset;
};

struct batch_limits {
    unsigned max_requests = 256, max_extents = 4096;
    size scratch_bytes = scratch_size, max_read_bytes = 1 << 20, merge_gap_bytes = 0;
    unsigned gather_sectors = 0;
    bool prefetch = false;
    size prefetch_budget = 32ull << 20;
};
struct batch_plan {
    unsigned generation, mount;
};
struct batch_stats {
    size requested_bytes{}, physical_bytes{}, logical_bytes{}, source_reads{}, merged_reads{}, scratch_peak{},
        completed_requests{}, prefetch_bytes{};
};
struct batch_failure {
    failure cause;
    unsigned request;
    size logical_position, completed_bytes, completed_requests;
};
class batch_reader {
    struct piece {
        size at, length, destination;
        unsigned request;
    };
    static_assert(sizeof(piece) <= 64 && alignof(piece) <= 64 && sizeof(read_request) <= 64 &&
                  alignof(read_request) <= 64);
    struct bank {
        std::vector<piece> parts;
        std::vector<size> lengths;
        batch_policy policy{};
        size destination{}, requested{};
    };
    bank live_, next_;
    batch_plan current_{};
    batch_limits limits_;
    std::vector<std::byte> scratch_;
    std::vector<size> remaining_;
    std::vector<byte_range> hints_;
    std::vector<std::byte> staging_;
    explicit batch_reader(batch_limits l) : limits_(l), scratch_(l.scratch_bytes), remaining_(l.max_requests) {
        if (l.prefetch)
            hints_.resize(l.max_extents);
        staging_.resize(size(l.gather_sectors) * 2352);
        for (auto p : {&live_, &next_}) {
            p->parts.reserve(l.max_extents);
            p->lengths.reserve(l.max_requests);
        }
    }

    // Read and prefetch can block in a source backend. Keep the in-memory
    // work bounded by the buffers reserved at open, including gap retries.
    [[=hoshino::hot]] std::span<byte_range> prefetch_ranges(track_info g) noexcept
        pre(live_.parts.size() <= hints_.size()) {
        auto ranges = std::span(hints_).first(live_.parts.size());
        for (unsigned i = 0; i < ranges.size(); ++i) {
            auto r = live_.parts[i];
            auto begin = g.first + r.at / block_size;
            auto end = g.first + (r.at + r.length + 2047) / block_size;
            ranges[i] = {begin * g.stride, (end - begin) * g.stride};
        }
        std::ranges::sort(ranges, {}, &byte_range::begin);
        return ranges;
    }
    [[=hoshino::hot]] std::pair<unsigned,size> read_window(unsigned i) const noexcept pre(i < live_.parts.size()) {
        const auto &parts = live_.parts;
        auto first = parts[i].at, end = first + parts[i].length;
        unsigned j = i + 1;
        if (live_.policy == batch_policy::coalesced) {
            while (j < parts.size()) {
                auto r = parts[j];
                if (r.at > end && r.at - end > limits_.merge_gap_bytes)
                    break;
                auto next = std::max(end, r.at + r.length);
                if (next - first > std::min(limits_.max_read_bytes, limits_.scratch_bytes))
                    break;
                ++j;
                end = next;
            }
        }
        return {j, end};
    }
    [[=hoshino::hot]] void scatter(piece r, size source_offset, buffer dst, batch_stats &stats) noexcept
        pre(r.destination + r.length <= dst.size() && source_offset + r.length <= scratch_.size()) {
        std::memcpy(dst.data() + r.destination, scratch_.data() + source_offset, r.length);
        remaining_[r.request] -= r.length;
        if (!remaining_[r.request]) ++stats.completed_requests;
    }

  public:
    static result<batch_reader> open(batch_limits l = {}) {
        if (l.gather_sectors > 128 || !l.max_requests || !l.max_extents || !l.max_read_bytes || !l.scratch_bytes ||
            l.scratch_bytes > std::vector<std::byte>{}.max_size())
            return fail(error_code::invalid_argument, operation::read);
        return batch_reader(l);
    }
    batch_reader(const batch_reader &) = delete;
    batch_reader(batch_reader &&) = default;
    result<batch_plan> prepare(const iso9660 &fs, std::span<const read_request> requests, size capacity,
                               batch_policy policy = batch_policy::request_order) {
        using enum error_code;
        if (requests.size() > limits_.max_requests)
            return fail(capacity_exceeded, operation::read);
        auto &p = next_;
        p.parts.clear();
        p.lengths.clear();
        p.destination = capacity;
        p.requested = 0;
        p.policy = policy;
        for (unsigned i = 0; i < requests.size(); ++i) {
            auto r = requests[i];
            auto record = fs.stat(r.file);
            if (!record) {
                auto e = record.error();
                e.record = i;
                return std::unexpected(e);
            }
            auto bad = [&](error_code c) { return fail(c, operation::read, r.offset, r.length, capacity, i); };
            if (record->directory())
                return bad(invalid_argument);
            byte_range target{r.destination_offset, r.length};
            if (!target.fits(capacity))
                return bad(insufficient_buffer);
            if (!byte_range{r.offset, r.length}.fits(record->length))
                return bad(out_of_bounds);
            for (auto prev : requests.first(i))
                if (target.intersects({prev.destination_offset, prev.length}))
                    return bad(invalid_argument);
            p.requested += r.length;
            p.lengths.push_back(r.length);
            auto ranges = fs.extents(r.file)??;
            for (auto extent : ranges) {
                if (!r.length)
                    break;
                if (r.offset >= extent.length) {
                    r.offset -= extent.length;
                    continue;
                }
                auto count = std::min(extent.length - r.offset, r.length);
                auto pos = extent.begin + r.offset;
                r.offset = 0;
                while (count) {
                    size n = std::min({count, limits_.scratch_bytes, limits_.max_read_bytes});
                    if (p.parts.size() == limits_.max_extents)
                        return bad(capacity_exceeded);
                    p.parts.push_back({pos, n, r.destination_offset, i});
                    count -= n;
                    r.length -= n;
                    pos += n;
                    r.destination_offset += n;
                }
            }
            if (r.length)
                return bad(invalid_extent);
        }
        if (policy != batch_policy::request_order)
            std::sort(p.parts.begin(), p.parts.end(), [](piece a, piece b) {
                return std::tie(a.at, a.request, a.destination) < std::tie(b.at, b.request, b.destination);
            });
        std::swap(live_, next_);
        current_ = {detail::generation(), fs.id(0).generation};
        return current_;
    }
    hoshino::result<batch_stats, batch_failure> execute(const iso9660 &fs, batch_plan plan, buffer dst) {
        auto reject = [](error_code c) {
            return std::unexpected(batch_failure{failure{c, operation::read}, ~0u, 0, 0, 0});
        };
        if (!current_.generation || plan.generation != current_.generation || plan.mount != current_.mount ||
            plan.mount != fs.id(0).generation || fs.records().empty() || scratch_.empty())
            return reject(error_code::stale_handle);
        if (dst.size() < live_.destination)
            return reject(error_code::insufficient_buffer);
        auto &parts = live_.parts;
        batch_stats stats{};
        stats.requested_bytes = live_.requested;
        std::copy(live_.lengths.begin(), live_.lengths.end(), remaining_.begin());
        stats.completed_requests = std::count(live_.lengths.begin(), live_.lengths.end(), 0ull);
        if (limits_.prefetch) {
            auto ranges = prefetch_ranges(fs.media().describe());
            stats.prefetch_bytes = fs.media().physical().prefetch(ranges, limits_.prefetch_budget);
        }
        size copied = 0;
        for (unsigned i = 0; i < parts.size();) {
            const auto first = parts[i].at;
            const auto [j, end] = read_window(i);
            reader_stats reads;
            auto chunk = buffer(scratch_).first(end - first);
            auto loaded = staging_.empty() ? fs.media().read_logical(first, chunk, &reads)
                                           : fs.media().gather(first, chunk, staging_, reads);
            stats.physical_bytes += reads.physical_bytes;
            stats.source_reads +=
                staging_.empty() && reads.sectors_visited ? reads.sectors_visited : reads.read_calls;
            stats.logical_bytes += end - first;
            stats.merged_reads += j - i - 1;
            stats.scratch_peak = std::max(stats.scratch_peak, end - first + reads.scratch_peak);
            for (unsigned k = i; k < j; ++k) {
                auto r = parts[k];
                if (!loaded && j - i > 1 && limits_.merge_gap_bytes) {
                    // A bad gap is irrelevant. Isolate the failed request before attributing the error.
                    reader_stats retry;
                    auto one = fs.media().read_logical(r.at, buffer(scratch_).first(r.length), &retry);
                    if (!one)
                        return std::unexpected(batch_failure{one.error(), r.request, r.at + one.error().completed,
                                                             copied, stats.completed_requests});
                    stats.physical_bytes += retry.physical_bytes;
                    stats.source_reads += retry.sectors_visited ? retry.sectors_visited : retry.read_calls;
                    stats.logical_bytes += r.length;
                } else if (!loaded && r.at + r.length > first + loaded.error().completed) {
                    return std::unexpected(batch_failure{loaded.error(), r.request,
                                                         first + loaded.error().completed, copied,
                                                         stats.completed_requests});
                }
                scatter(r, loaded || !limits_.merge_gap_bytes ? r.at - first : 0, dst, stats);
                copied += r.length;
            }
            i = j;
        }
        return stats;
    }
};
}
