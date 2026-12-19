export module mojo.rez;
import std;
import norma;

export namespace mojo::rez {
using namespace norma;
struct [[=on_disc{24}]] record {
    unsigned offset, stored, allocation;
    std::uint16_t type, flags;
    unsigned opaque_a, opaque_b;
    constexpr byte_range range() const { return {offset, stored}; }
    constexpr bool zero() const { return !offset && !stored && !allocation && !type && !flags; }
    constexpr bool aligned() const { return !(offset % 2048) && !(stored % 2048); }
    constexpr bool compressed() const { return type != 19 && (flags & 1); }
};
inline constexpr digest reviewed_elf{0xf2736fe905ffa92aull,0x0fb9e8745fc3bf19ull};
inline constexpr digest reviewed_rez{0x551bf5b43f3703aaull,0xe3fb17c68af358e8ull};
inline bool revision(std::string_view elf, std::string_view archive) {
    return elf == hex(reviewed_elf) && archive == hex(reviewed_rez);
}
inline bool supported(record r) {
    return r.aligned() &&
           ((r.type == 19 && r.flags == 2048) ||
            ((r.type == 1 || r.type == 24 || r.type == 26 || r.type == 29 || r.type == 44) && r.flags <= 1));
}

inline bool contains(record parent, record child) {
    return parent.flags <= parent.stored &&
           byte_range{parent.offset, parent.stored - parent.flags}.contains(child.range());
}
struct directory {
    source input;
    unsigned first;
    size table;
    std::vector<record> slots;

    static result<directory> open(source s, limits lim = {}) {
        if (s.length() < 2048)
            return fail(error_code::unexpected_eof, operation::archive, s.length());
        auto footer = s.load<8>(s.length() - 2048 + 4)??;
        cursor c(footer);
        auto id = c.read_le<unsigned>()??;
        auto count = c.read_le<unsigned>()??;
        size length = size(count) * 24;
        size padded = (length + 2047) / 2048 * 2048;
        if (!count || size(id) + count > size(1) << 32 || padded > s.length() - 2048)
            return fail(error_code::invalid_header, operation::archive, s.length() - 2048);
        if (count > lim.archive_records || length > lim.metadata)
            return fail(error_code::capacity_exceeded, operation::archive);
        directory d{s, id, s.length() - 2048 - padded, {}};
        d.slots.reserve(count);
        auto table = s.subrange({d.table, length})??;
        std::array<std::byte, 24 * 256> block{};
        auto consume = [&](bytes b) -> result<void> {
            cursor in(b);
            while (in.remaining())
                d.slots.push_back(in.record<record>()??);
            return {};
        };
        table.stream(block, consume)??;
        return d;
    }
    result<source> stored(record r) const {
        return norma::archive::open_stored(input,r.range(),table);
    }
    result<std::vector<record>> children(record parent, unsigned budget) const {
        if (parent.type != 19 || parent.flags < 16 || parent.flags > parent.stored || !parent.range().fits(table))
            return fail(error_code::invalid_record, operation::archive, parent.offset);
        size pos = size(parent.offset) + parent.stored - parent.flags;
        auto tail = input.subrange({pos, parent.flags})??;
        auto b = tail.materialize(65535)??;
        cursor c(b);
        auto count = c.read_le<unsigned>()??;
        c.advance(12)??;
        if (size(count) * 24 + 16 > parent.flags)
            return fail(error_code::invalid_record, operation::archive, pos);
        if (count > budget)
            return fail(error_code::capacity_exceeded, operation::archive, pos);
        std::vector<record> out;
        out.reserve(count);
        for (unsigned i = 0; i < count; ++i)
            out.push_back(c.record<record>()??);
        return out;
    }
};
inline result<unsigned> logical_size(bytes data, unsigned allocation, limits lim = {}) {
    auto length = cursor(data).read_le<unsigned>()??;
    if (!length || length > allocation)
        return fail(error_code::invalid_header, operation::decode, 0, allocation, length);
    if (length > lim.expansion)
        return fail(error_code::capacity_exceeded, operation::decode, 0, lim.expansion, length);
    return length;
}
// Copy from the growing prefix. A distance smaller than the run length is legal.
inline result<decoded> expand(bytes data, buffer dest, unsigned allocation, limits lim = {}) {
    auto length = logical_size(data, allocation, lim)??;
    if (length > dest.size())
        return fail(error_code::insufficient_buffer, operation::decode, 0, length, dest.size());
    size p = 4, q = 0;
    while (q < length) {
        if (p >= data.size())
            return fail(error_code::unexpected_eof, operation::decode, p);
        auto op = std::to_integer<unsigned>(data[p++]);
        unsigned n = op & 127;
        if (!n || n > length - q)
            return fail(error_code::invalid_record, operation::decode, p - 1, length - q, n);
        if (op & 128) {
            if (data.size() - p < n)
                return fail(error_code::unexpected_eof, operation::decode, p);
            std::memmove(dest.data() + q, data.data() + p, n);
            q += n;
            p += n;
        } else {
            if (data.size() - p < 2)
                return fail(error_code::unexpected_eof, operation::decode, p);
            auto distance = cursor(data.subspan(p, 2)).read_le<std::uint16_t>()??;
            if (!distance || distance > q)
                return fail(error_code::invalid_record, operation::decode, p, q, distance);
            p += 2;
            for (unsigned j = 0; j < n; ++j, ++q)
                dest[q] = dest[q - distance];
        }
    }
    return decoded{p, q};
}
struct workspace {
    std::vector<std::byte> packed, decoded_bytes;
    result<decoded> unpack(const source &s, unsigned allocation, limits lim = {}) {
        if (s.length() > lim.expansion)
            return fail(error_code::capacity_exceeded, operation::decode, s.origin());
        packed.resize(s.length());
        s.read_exact(0, packed)??;
        auto length = logical_size(packed, allocation, lim)??;
        decoded_bytes.resize(length);
        return expand(packed, decoded_bytes, allocation, lim);
    }
};
}
