export module norma.report:identify;
import std;
import hoshino;
import norma;

export namespace norma {
struct disc_fingerprint {
    hoshino::hash128 digest;
    size logical_bytes;
    unsigned components, format_version;
    bool operator==(const disc_fingerprint &) const = default;
};
inline result<disc_fingerprint> fingerprint(const disc &d, const iso9660 &fs, limits lim = {}) {
    if (d.token() != fs.media().token())
        return fail(error_code::stale_handle, operation::hash);
    auto pvd = fs.descriptor()??;
    std::vector<std::byte> config;
    std::array<std::byte, 52> header{};
    unsigned mask = 1;
    size file_length = 0;
    auto id = fs.find("SYSTEM.CNF");
    if (id) {
        auto file = fs.open(*id)??;
        config = file.materialize(lim.config_bytes)??;
        auto cfg = system_cnf::parse(source(config), lim)??;
        mask |= 2;
        if (!cfg.boot().empty()) {
            auto boot = fs.open(cfg.validate(fs)??)??;
            auto elf = elf32::open(boot, lim)??;
            header = boot.load<52>()??;
            file_length = boot.length();
            mask |= 4;
        }
    } else if (id.error().code != error_code::not_found)
        return std::unexpected(id.error());
    // The supported host is little endian. Never feed native struct padding.
    static_assert(std::endian::native == std::endian::little);
    constexpr std::string_view domain = "norma.ps2.metadata.v1";
    std::array<size, 6> fields{d.logical().length(), mask,        pvd.size(),
                               config.size(),        file_length, (mask & 4) ? 52u : 0u};
    hoshino::lane_hasher h(0, domain.size() + sizeof(fields) + pvd.size() + config.size() + fields.back());
    h.feed(domain.data(), domain.size());
    h.feed(fields.data(), sizeof(fields));
    h.feed(pvd.data(), pvd.size());
    h.feed(config.data(), config.size());
    h.feed(header.data(), fields.back());
    return disc_fingerprint{h.finish(), fields[0], mask, 1};
}
enum class path_table_policy { ignore, verify_if_present, require };
// Return the number of copies checked. Compare the directory sequence after
// decoding each table's own byte order. Directory numbering starts at one.
inline result<unsigned> verify_path_tables(const iso9660 &fs,
                                           path_table_policy policy = path_table_policy::verify_if_present,
                                           limits lim = {}) {
    using enum error_code;
    if (policy == path_table_policy::ignore)
        return 0;
    auto pvd = fs.descriptor()??;
    cursor c(bytes(pvd).subspan(132));
    auto length = c.dual<unsigned>()??;
    std::array<unsigned, 4> lba{};
    for (unsigned i = 0; i < 4; ++i) {
        auto n = i < 2 ? c.read_le<unsigned>() : c.read_be<unsigned>();
        lba[i] = n??;
    }
    if (!length && lba == std::array<unsigned, 4>{} && policy != path_table_policy::require)
        return 0;
    if (!length || !lba[0] || !lba[2])
        return fail(invalid_header, operation::volume, 132);
    auto rows = fs.records();
    if (rows.empty())
        return fail(stale_handle, operation::volume);
    auto count = std::ranges::count_if(rows, [](auto &r) { return r.directory(); });
    if (count > 65535 || count > lim.records || length + size(count) * 32 > lim.metadata)
        return fail(capacity_exceeded, operation::volume);
    struct directory {
        size address;
        unsigned index;
    };
    std::vector<directory> by_address;
    by_address.reserve(count);
    for (unsigned i = 0; i < rows.size(); ++i)
        if (rows[i].directory()) {
            auto pieces = fs.extents(fs.id(i))??;
            by_address.push_back({pieces.front().begin, i});
        }
    std::ranges::sort(by_address, {}, &directory::address);
    std::vector<unsigned> sequence(count), seen(count);
    unsigned copies = 0;
    for (unsigned i = 0; i < 4; ++i)
        if (lba[i]) {
            size start = size(lba[i]) * 2048;
            if (!byte_range{start, length}.fits(fs.volume_bytes()))
                return fail(invalid_extent, operation::volume, start);
            auto table = fs.media().logical().subrange({start, length})??;
            auto storage = table.materialize(lim.metadata)??;
            bytes data(storage);
            unsigned ordinal = 0, previous = 1;
            for (size p = 0; p < data.size();) {
                auto bad = fail(inconsistent_metadata, operation::directory, start + p, 0, 0, ordinal);
                if (data.size() - p < 8 || ordinal >= sequence.size())
                    return bad;
                unsigned n = std::to_integer<unsigned>(data[p]), attr = std::to_integer<unsigned>(data[p + 1]);
                size consumed = 8 + n + n % 2;
                if (!n || consumed > data.size() - p || (n % 2 && data[p + 8 + n] != std::byte{}))
                    return bad;
                auto address = (size(i >= 2 ? hoshino::load_be<unsigned>(data, p + 2) : hoshino::load_le<unsigned>(data, p + 2)) + attr) * 2048;
                auto parent = i >= 2 ? hoshino::load_be<std::uint16_t>(data, p + 6) : hoshino::load_le<std::uint16_t>(data, p + 6);
                auto it = std::ranges::lower_bound(by_address, address, {}, &directory::address);
                if (it == by_address.end() || it->address != address)
                    return bad;
                auto index = it->index;
                auto &mark = seen[it - by_address.begin()];
                if (mark == i + 1 || rows[index].attributes != attr)
                    return bad;
                mark = i + 1;
                if (ordinal == 0) {
                    if (index || parent != 1 || n != 1 || data[p + 8] != std::byte{})
                        return bad;
                } else if (parent < previous || parent > ordinal || rows[index].parent != sequence[parent - 1] ||
                           fs.name(index) != text_view(data.subspan(p + 8, n)))
                    return bad;
                if (copies && sequence[ordinal] != index)
                    return bad;
                sequence[ordinal++] = index;
                previous = parent;
                p += consumed;
            }
            if (ordinal != sequence.size())
                return fail(invalid_record, operation::directory, start + length);
            ++copies;
        }
    return copies;
}
}
