export module norma:source;
import std;
import hoshino;
import :binary;
import :error;
import :limits;

export namespace norma {
namespace detail {
struct backend {
    virtual result<void> read(offset, buffer, reader_stats *) const noexcept = 0;
    virtual size prefetch(std::span<const byte_range>, size) const noexcept { return 0; }
    virtual ~backend() = default;
};
inline unsigned generation() noexcept {
    static std::atomic<unsigned> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}
}
class source {
    std::shared_ptr<const detail::backend> owner_;
    bytes memory_{};
    byte_range window_{};

  public:
    source() = default;
    explicit source(bytes data) : memory_(data), window_{0, data.size()} {}
    source(std::shared_ptr<const detail::backend> owner, size length)
        : owner_(std::move(owner)), window_{0, length} {}
    size prefetch(std::span<const byte_range> sorted, size budget) const noexcept {
        if (!owner_ || origin())
            return 0;
        for (auto r : sorted)
            if (!r.fits(length()))
                return 0;
        return owner_->prefetch(sorted, budget);
    }
    size length() const noexcept { return window_.length; }
    offset origin() const noexcept { return window_.begin; }
    result<source> subrange(byte_range r) const noexcept {
        if (!r.fits(length()))
            return fail(error_code::out_of_bounds, operation::read, origin(), length(), r.begin);
        auto child = *this;
        child.window_ = {origin() + r.begin, r.length};
        return child;
    }
    result<void> read_exact(offset at, buffer dst, reader_stats *stats = nullptr) const noexcept {
        if (!byte_range{at, dst.size()}.fits(length()))
            return fail(error_code::unexpected_eof, operation::read, origin() + std::min(at, length()), dst.size(),
                        at > length() ? 0 : length() - at);
        if (dst.empty())
            return {};
        if (stats)
            ++stats->read_calls;
        if (owner_) {
            owner_->read(origin() + at, dst, stats)??;
            if (stats)
                stats->logical_bytes += dst.size();
            return {};
        }
        if (!byte_range{origin() + at, dst.size()}.fits(memory_.size()))
            return fail(error_code::stale_handle, operation::read);
        std::memmove(dst.data(), memory_.data() + origin() + at, dst.size());
        if (stats) {
            stats->physical_bytes += dst.size();
            stats->logical_bytes += dst.size();
        }
        return {};
    }
    template <unsigned N> result<std::array<std::byte, N>> load(offset at = 0) const noexcept {
        std::array<std::byte, N> b;
        read_exact(at, b)??;
        return b;
    }
    result<std::vector<std::byte>> materialize(size budget) const {
        if (length() > budget || length() > std::vector<std::byte>{}.max_size())
            return fail(error_code::capacity_exceeded, operation::read, origin(), budget, length());
        std::vector<std::byte> b(length());
        read_exact(0, b)??;
        return b;
    }
    template <class F> result<void> stream(buffer scratch, F &&consume, reader_stats *stats = nullptr) const {
        if (scratch.empty())
            return fail(error_code::insufficient_buffer, operation::read);
        if (stats)
            stats->scratch_peak = std::max<size>(stats->scratch_peak, scratch.size());
        for (size p = 0; p < length();) {
            auto chunk = scratch.first(std::min<size>(scratch.size(), length() - p));
            read_exact(p, chunk, stats)??;
            consume(bytes(chunk))??;
            p += chunk.size();
        }
        return {};
    }
};
using path = std::filesystem::path;
result<source> open_file(const path &, limits = {}, trace = {});
result<void> extract(const source &, const path &, buffer, trace = {});
// Both callbacks are borrowed only during this synchronous publication.
using writer = std::function_ref<result<void>(bytes)>;
using producer = std::function_ref<result<void>(const writer &)>;
result<size> publish_file(const path &, bool, producer);
namespace detail {
result<source> mapping_candidate(const path &);
result<source> open_relative(const path &, std::string_view, limits, trace);
}
}

// Keep callback and file effects visible when the partition publishes its summaries.

namespace norma::native {
namespace os = hoshino::win32;
auto io(operation op, offset at = 0) {
    return [=](std::error_code ec) {
        auto code = os::not_found(ec) ? error_code::not_found
                  : os::already_exists(ec) ? error_code::output_exists
                                           : error_code::io_failure;
        return failure{code, op, at, 0, 0, 0, ec};
    };
}
using handle = hoshino::win32::owned_handle;
struct file final : detail::backend {
    handle h;
    hoshino::win32::mapped_view<std::byte> view;
    trace log;
    size prefetch(std::span<const byte_range> ranges, size budget) const noexcept override {
        if (!view)
            return 0;
        const size page = os::page_size();
        budget -= budget % page;
        std::array<os::memory_range, 64> batch{};
        unsigned n = 0;
        size total = 0, last = 0;
        auto flush = [&]() {
            bool ok = os::prefetch(std::span(batch).first(n));
            n = 0;
            return ok;
        };
        for (auto r : ranges) {
            if (!r.length || !budget)
                continue;
            auto begin = std::max(last, r.begin / page * page);
            auto end = (r.begin + r.length + page - 1) / page * page;
            if (begin >= end)
                continue;
            auto len = std::min(end - begin, budget);
            if (n && begin == last)
                batch[n - 1].bytes += len;
            else {
                if (n == batch.size() && !flush())
                    return 0;
                batch[n++] = {view.get() + begin, len};
            }
            total += len;
            budget -= len;
            last = begin + len;
        }
        return flush() ? total : 0;
    }
    ~file() {
        view.reset();
        log.on_trace({event_kind::closed, 0});
    }
    result<void> read(offset at, buffer b, reader_stats *stats) const noexcept override {
        const auto start = at;
        if (view) {
            // Copy only our own read-only file view. An inaccessible mapped
            // page must yield a failed read instead of escaping the reader.
            const auto n = os::guarded_copy(view.get() + at, b) ?? io(operation::read, at);
            if (n != b.size())
                return fail(error_code::unexpected_eof, operation::read, at, b.size(), n);
            if (stats)
                stats->physical_bytes += n;
            return {};
        }
        while (!b.empty()) {
            // Synchronous handle, explicit byte offset for each request.
            auto status = os::read_at(h.get(), at, b);
            if (!status || !*status) {
                auto e = status ? failure{error_code::unexpected_eof, operation::read, at}
                                : io(operation::read, at)(status.error());
                e.completed = at - start;
                return std::unexpected(e);
            }
            if (stats)
                stats->physical_bytes += *status;
            b = b.subspan(*status);
            at += *status;
        }
        return {};
    }
};
result<source> open(const path &p, limits lim, trace log, const path *root = nullptr, bool mapped = false) {
    if (p.empty() || p.native().contains(wchar_t{}))
        return fail(error_code::invalid_path, operation::open);
    auto f = std::make_shared<file>();
    f->h = os::open_read(p) ?? io(operation::open);
    if (root) {
        auto dir = os::open_directory(*root) ?? io(operation::open);
        auto parent = os::final_path(dir.get()) ?? io(operation::open);
        auto child = os::final_path(f->h.get()) ?? io(operation::open);
        auto prefix = parent.native();
        if (!prefix.ends_with(L'\\'))
            prefix += L'\\';
        if (!child.native().starts_with(prefix))
            return fail(error_code::invalid_path, operation::cue);
    }
    const size n = os::file_size(f->h.get()) ?? io(operation::open);
    if (n > lim.source_bytes)
        return fail(error_code::capacity_exceeded, operation::open, 0, lim.source_bytes, n);
    if (mapped && n)
        f->view = os::map_whole(f->h.get()) ?? io(operation::open);
    f->log = log;
    log.on_trace({event_kind::opened, n});
    return source(std::move(f), n);
}
}
namespace norma {
result<source> detail::mapping_candidate(const path &p) { return native::open(p, {}, {}, nullptr, true); }
result<source> open_file(const path &p, limits lim, trace log) { return native::open(p, lim, log); }
result<source> detail::open_relative(const path &p, std::string_view name, limits lim, trace log) {
    auto w = hoshino::win32::widen_utf8(name) ?? native::io(operation::cue);
    auto root = p.has_parent_path() ? p.parent_path() : path(L".");
    return native::open(root / path(w), lim, log, &root);
}
result<size> publish_file(const path &p, bool overwrite, producer generate) {
    using namespace native;
    if (p.empty() || p.native().contains(wchar_t{}))
        return fail(error_code::invalid_path, operation::write);
    size done{};
    auto emit = [&](void *file) -> result<void> {
        auto write = [&](bytes data) -> result<void> {
            hoshino::win32::write_all(file, data) ?? io(operation::write, done);
            done += data.size();
            return {};
        };
        return generate(write);
    };
    hoshino::win32::publish_stream(p, overwrite, L".norma-part", emit, io(operation::write))??;
    return done;
}
result<void> extract(const source &src, const path &p, buffer scratch, trace log) {
    auto done = norma::publish_file(p, false, [&](const writer &write) {
        return src.stream(scratch, write);
    })??;
    log.on_trace({event_kind::extracted, done});
    return {};
}
}
