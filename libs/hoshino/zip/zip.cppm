module;
#include <zstd.h>
export module hoshino.zip;
import hoshino;
import std;

namespace hoshino::zip_detail {
using u16 = std::uint16_t;
using u32 = std::uint32_t;
struct eocd {
    u32 signature;
    u16 disk, directory_disk, entries, count;
    u32 directory_bytes, directory_offset;
    u16 comment_bytes;
};
struct central_header {
    u32 signature;
    u16 creator, version, flags, method, time, date;
    u32 crc, compressed, length;
    u16 name_bytes, extra_bytes, comment_bytes, disk, attributes;
    u32 external, local_offset;
};
struct local_header {
    u32 signature;
    u16 version, flags, method, time, date;
    u32 crc, compressed, length;
    u16 name_bytes, extra_bytes;
};
consteval {
    check_record(^^eocd, 22, "ZIP");
    check_record(^^central_header, 46, "ZIP");
    check_record(^^local_header, 30, "ZIP");
}
struct extent {
    std::uint64_t begin, length;
    constexpr bool fits(std::uint64_t limit) const noexcept { return begin <= limit && length <= limit - begin; }
    constexpr bool intersects(extent r) const noexcept {
        return length && r.length && (begin <= r.begin ? r.begin - begin < length : begin - r.begin < r.length);
    }
};
inline std::string_view text(std::span<const std::byte> b) noexcept {
    return {reinterpret_cast<const char *>(b.data()), b.size()};
}
}

export namespace hoshino::zip {
enum class error : std::uint8_t {
    truncated,
    invalid_extent,
    invalid_header,
    invalid_record,
    unsupported,
    capacity_exceeded,
    inconsistent_metadata,
    ambiguous_name,
    not_found,
    checksum_mismatch,
};
struct failure {
    error code;
    std::uint64_t at{}; // byte offset in the archive
};
template <class T> using result = hoshino::result<T, failure>;

struct reader_errors {
    using error = failure;
    static failure make(binary_error, std::size_t at, std::uint64_t = 0, std::uint64_t = 0) noexcept {
        return {zip::error::truncated, at};
    }
};

[[=hoshino::pure]] inline std::uint32_t crc32(std::span<const std::byte> input) noexcept {
    return ~hoshino::crc::fold<0xedb88320u>(~0u, input.data(), input.size(),
        [](std::uint32_t crc, const std::byte *p, std::size_t n) noexcept {
            return hoshino::crc::words<0xedb88320u>(crc, p, n);
        });
}

// Names and compressed views borrow the archive. No paths are extracted.
struct member {
    std::string_view name;
    std::span<const std::byte> body;
    unsigned method, length, checksum;
    result<std::vector<std::byte>> unpack(unsigned limit) const {
        if (length > limit || length > 128u << 20)
            return std::unexpected(failure{error::capacity_exceeded});
        std::vector<std::byte> out(length);
        if (method == 93) {
            if (ZSTD_findFrameCompressedSize(body.data(), body.size()) != body.size() ||
                ZSTD_decompress(out.data(), out.size(), body.data(), body.size()) != length)
                return std::unexpected(failure{error::invalid_record});
        } else if (method == 0 && length == body.size())
            std::ranges::copy(body, out.begin());
        else
            return std::unexpected(failure{error::invalid_extent});
        if (crc32(out) != checksum)
            return std::unexpected(failure{error::checksum_mismatch});
        return out;
    }
};

struct view {
    std::vector<member> members;
    result<member> find(std::string_view name) const {
        for (auto &m : members)
            if (m.name == name)
                return m;
        return std::unexpected(failure{error::not_found});
    }
    static result<view> parse(std::span<const std::byte> data) {
        using namespace zip_detail;
        using cursor = byte_reader<reader_errors>;
        auto fail = [](error e, std::uint64_t at = 0) { return std::unexpected(failure{e, at}); };
        constexpr std::size_t tail_bytes = encoded_size<eocd>(), local_bytes = encoded_size<local_header>();
        if (data.size() < tail_bytes || data.size() > 128u << 20)
            return fail(error::invalid_extent);
        const std::uint64_t end = data.size() - tail_bytes;
        auto tail = cursor(data.last(tail_bytes)).record<eocd>()??;
        const std::uint64_t directory = tail.directory_offset;
        if (tail.signature != 0x06054b50 || tail.disk || tail.directory_disk || tail.comment_bytes || !tail.count ||
            tail.count > 256 || tail.entries != tail.count || directory > end || tail.directory_bytes != end - directory)
            return fail(error::invalid_header, end);

        cursor entries(data.subspan(directory, tail.directory_bytes));
        view z;
        z.members.reserve(tail.count);
        std::array<extent, 256> extents;
        std::uint64_t total = 0;
        for (unsigned i = 0; i < tail.count; ++i) {
            const std::uint64_t p = directory + entries.position();
            auto entry = entries.record<central_header>();
            if (!entry || entry->signature != 0x02014b50 || entry->disk)
                return fail(error::invalid_record, p);
            const auto &c = *entry;
            const std::uint64_t a = c.local_offset;
            const std::uint64_t skip = std::uint64_t(c.extra_bytes) + c.comment_bytes;
            if (!c.name_bytes || c.name_bytes > 1024 || c.name_bytes + skip > entries.remaining() ||
                !extent{a, local_bytes}.fits(directory) || (c.flags & ~0x800u) || (c.method != 0 && c.method != 93) ||
                (c.method == 0 && c.length != c.compressed))
                return fail(error::unsupported, p);
            total += c.length;
            if (total > 128u << 20)
                return fail(error::capacity_exceeded, p);
            auto name = text(entries.read_bytes(c.name_bytes)??);
            entries.advance(skip)??;
            cursor content(data.subspan(a, directory - a));
            const auto local = content.record<local_header>()??;
            const std::uint64_t header = content.position() + c.name_bytes + local.extra_bytes;
            const extent range{a, header + c.compressed};
            if (!range.fits(directory) || local.signature != 0x04034b50 || local.name_bytes != c.name_bytes ||
                local.flags != c.flags || local.method != c.method || local.crc != c.crc ||
                local.compressed != c.compressed || local.length != c.length ||
                text(content.read_bytes(local.name_bytes)??) != name)
                return fail(error::inconsistent_metadata, a);
            for (auto r : std::span(extents).first(i))
                if (r.intersects(range))
                    return fail(error::invalid_extent, a);
            extents[i] = range;
            if (name.contains('\0') || z.find(name))
                return fail(error::ambiguous_name, p);
            content.advance(local.extra_bytes)??;
            z.members.push_back({name, content.read_bytes(c.compressed)??, c.method, c.length, c.crc});
        }
        if (entries.remaining())
            return fail(error::invalid_extent, directory + entries.position());
        return z;
    }
};
}
