export module norma:iso9660;
import std;
import hoshino;
import :binary;
import :source;
import :disc;
import :limits;
import :error;

import :disc_paths;

export namespace norma {
enum class lookup_policy { linear, hashed };
struct mount_options {
    lookup_policy lookup = lookup_policy::linear;
    // Reduce hash bits only to exercise collisions in a fixture.
    size hash_mask = ~size{};
};
struct [[=hoshino::packed{16, 8}]] lookup_entry {
    size hash;
    unsigned record, parent;
};
static_assert(sizeof(lookup_entry) == 16 && alignof(lookup_entry) <= 16);
// slot: the row in the directory table; generation: the table that issued it.
using file_id = hoshino::handle<struct file_tag>;
struct file_record {
    size length{};
    unsigned first_extent{}, extent_count{}, name_offset{}, name_length{}, parent{}, flags{};
    unsigned first_child{}, children{}, depth{}, attributes{};
    bool directory() const noexcept { return flags & 2; }
};
static_assert(sizeof(file_record) <= 64 && alignof(file_record) <= 64 && sizeof(file_id) == 8);
namespace detail {
struct chain final : backend {
    source input;
    std::vector<byte_range> ranges;
    result<void> read(offset at, buffer out, reader_stats *stats) const noexcept override {
        const auto start = out.size();
        for (auto r : ranges) {
            if (at >= r.length) {
                at -= r.length;
                continue;
            }
            auto n = std::min<size>(r.length - at, out.size());
            auto part = input.read_exact(r.begin + at, out.first(n), stats);
            if (!part) {
                auto e = part.error();
                e.completed += start - out.size();
                return std::unexpected(e);
            }
            if (stats)
                stats->logical_bytes -= n;
            out = out.subspan(n);
            at = 0;
            if (out.empty())
                return {};
        }
        return fail(error_code::invalid_extent, operation::read, at);
    }
};
inline bool iso_match(std::string_view query, std::string_view name) {
    auto q = query.find(';'), n = name.find(';');
    if (q != query.npos && (n == name.npos || std::string_view(query.data() + q, query.size() - q) !=
                                       std::string_view(name.data() + n, name.size() - n)))
        return false;
    return hoshino::ascii::iequals(stem(query), stem(name));
}
}
class iso9660 {
    struct key {
        size parent, hash;
        auto operator<=>(const key &) const = default;
    };
    struct run {
        unsigned first, count;
    };
    using directory_map = hoshino::bounded_map<key, run>;
    std::pmr::vector<lookup_entry> index_;
    directory_map map_;
    mount_options options_;
    static key group(lookup_entry e) { return {e.parent, e.hash}; }
    size storage() const {
        return rows_.size() * sizeof(file_record) + extents_.size() * sizeof(byte_range) + names_.size() +
               index_.size() * sizeof(lookup_entry) + map_.storage_bytes();
    }
    result<void> build_index(limits lim) {
        if (options_.lookup == lookup_policy::linear)
            return {};
        size count = rows_.size() - 1;
        if (storage() + count * sizeof(lookup_entry) > lim.metadata)
            return fail(error_code::capacity_exceeded, operation::lookup);
        index_.reserve(count);
        for (unsigned i = 1; i < rows_.size(); ++i)
            index_.push_back({detail::path_key(name(i)) & options_.hash_mask, i, rows_[i].parent});
        std::sort(index_.begin(), index_.end(),
                  [](auto a, auto b) { return group(a) == group(b) ? a.record < b.record : group(a) < group(b); });
        if (count) {
            unsigned groups = 1;
            for (unsigned i = 1; i < count; ++i)
                groups += group(index_[i]) != group(index_[i - 1]);
            if (directory_map::required_bytes(groups) > lim.metadata - storage())
                return fail(error_code::capacity_exceeded, operation::lookup);
            auto table = directory_map::open(groups);
            if (!table)
                return fail(error_code::capacity_exceeded, operation::lookup);
            map_ = std::move(*table);
            for (unsigned i = 0; i < count;) {
                auto k = group(index_[i]);
                unsigned end = i + 1;
                while (end < count && group(index_[end]) == k)
                    ++end;
                if (!map_.insert(k, {i, end - i}))
                    return fail(error_code::capacity_exceeded, operation::lookup);
                i = end;
            }
        }
        return {};
    }
    disc media_;
    source input_;
    unsigned generation_ = detail::generation();
    std::pmr::vector<file_record> rows_;
    std::pmr::vector<byte_range> extents_;
    std::pmr::string names_, label_;
    explicit iso9660(std::pmr::memory_resource &memory)
        : index_(&memory), rows_(&memory), extents_(&memory), names_(&memory), label_(&memory) {}
    size volume_{}, primary_{};
    struct record {
        byte_range extent;
        std::string_view name;
        unsigned flags, attributes;
    };
    struct [[=on_disc{16}]] location {
        [[=dual_endian{}]] unsigned block;
        [[=dual_endian{}]] unsigned length;
    };
    [[=hoshino::pure]] static constexpr bool valid_entry(unsigned n, unsigned count, unsigned declared) noexcept {
        return n && count == declared && 33 + n + (n % 2 == 0) <= count;
    }
    result<record> parse(bytes data, size at) const {
        using enum error_code;
        auto bad = fail(invalid_record, operation::directory, at);
        if (data.size() < 34)
            return bad;
        auto u = [&](unsigned i) { return std::to_integer<unsigned>(data[i]); };
        unsigned n = u(32);
        if (!valid_entry(n, unsigned(data.size()), u(0)))
            return bad;
        cursor c(data.subspan(2));
        auto where = c.record<location>();
        cursor seq(data.subspan(28));
        auto disk = seq.dual<std::uint16_t>();
        if (!where || !disk)
            return fail(inconsistent_metadata, operation::directory, at);
        if (*disk != 1 || u(26) || u(27) || (u(25) & 0x60))
            return fail(unsupported_feature, operation::directory, at);
        byte_range r{(size(where->block) + u(1)) * block_size, where->length};
        if (!r.fits(volume_) || ((u(25) & 2) && (!r.length || (u(25) & 128))))
            return fail(invalid_extent, operation::directory, at);
        if ((u(25) & 128) && (!r.length || r.length % 2048))
            return bad;
        return record{r, text_view(data.subspan(33, n)), u(25), u(1)};
    }
    result<void> build(limits lim) {
        using enum error_code;
        bool found = false, end = false;
        for (size i = 16; i < 16 + 256 && i < input_.length() / 2048; ++i) {
            auto b = input_.load<2048>(i * 2048)??;
            if (text_view(b).substr(1, 5) != "CD001" || b[6] != std::byte{1})
                return fail(invalid_signature, operation::volume, i * 2048);
            unsigned type = std::to_integer<unsigned>(b[0]);
            if (type == 255) {
                if (!found) return fail(invalid_header, operation::volume, i * 2048);
                end = true;
                if ((i + 1) * 2048 > volume_)
                    return fail(invalid_extent, operation::volume, i * 2048);
                break;
            }
            if (type != 1)
                continue;
            if (found)
                return fail(inconsistent_metadata, operation::volume, i * 2048);
            found = true;
            primary_ = i * 2048;
            cursor c(b);
            c.seek(80)??;
            auto blocks = c.dual<unsigned>()??;
            c.seek(120)??;
            auto volumes = c.dual<std::uint16_t>()??;
            auto seq = c.dual<std::uint16_t>()??;
            auto stride = c.dual<std::uint16_t>()??;
            if (volumes != 1 || seq != 1 || stride != 2048)
                return fail(unsupported_feature, operation::volume, i * 2048 + 120);
            volume_ = size(blocks) * 2048;
            if (volume_ > input_.length())
                return fail(invalid_extent, operation::volume, i * 2048 + 80);
            auto root = parse(bytes(b).subspan(156, 34), i * 2048 + 156)??;
            if (!(root.flags & 2) || root.name.size() != 1 || root.name[0])
                return fail(invalid_record, operation::volume, i * 2048 + 156);
            if (!lim.records || lim.metadata < sizeof(file_record) + sizeof(byte_range))
                return fail(capacity_exceeded, operation::volume);
            rows_.push_back({root.extent.length, 0, 1, 0, 0, 0, 2});
            rows_.back().attributes = root.attributes;
            extents_.push_back(root.extent);
            c.seek(40)??;
            label_ = c.fixed(32)??;
            while (!label_.empty() && label_.back() == char{})
                label_.pop_back();
        }
        if (!found || !end)
            return fail(invalid_header, operation::volume);
        std::pmr::set<size> visited(rows_.get_allocator().resource());
        for (unsigned dir = 0; dir < rows_.size(); ++dir) {
            if (!rows_[dir].directory())
                continue;
            auto range = extents_[rows_[dir].first_extent];
            if (!visited.insert(range.begin).second)
                return fail(invalid_record, operation::directory, range.begin);
            rows_[dir].first_child = unsigned(rows_.size());
            bool pending = false;
            unsigned special = 0;
            for (size pos = 0; pos < range.length; pos += 2048) {
                std::array<std::byte, 2048> raw;
                auto b = buffer(raw).first(std::min<size>(2048, range.length - pos));
                input_.read_exact(range.begin + pos, b)??;
                for (unsigned p = 0; p < b.size();) {
                    auto at = range.begin + pos + p;
                    unsigned len = std::to_integer<unsigned>(b[p]);
                    if (!len)
                        break;
                    auto bad = fail(invalid_record, operation::directory, at);
                    if (len > b.size() - p)
                        return bad;
                    auto rec = parse(b.subspan(p, len), at)??;
                    p += len;
                    auto name = rec.name;
                    if (special < 2) {
                        if (name.size() != 1 || unsigned(name.front()) != special || !(rec.flags & 2))
                            return bad;
                        auto &ref = rows_[special ? rows_[dir].parent : dir];
                        if (rec.extent.begin != extents_[ref.first_extent].begin ||
                            rec.extent.length != ref.length)
                            return bad;
                        ++special;
                        continue;
                    }
                    if (name == "." || name == ".." || name.find_first_of("/\\") != name.npos)
                        return bad;
                    for (unsigned char ch : name)
                        if (ch < 32 || ch > 126)
                            return bad;
                    size needed = (rows_.size() + !pending) * sizeof(file_record) +
                                  (extents_.size() + 1) * sizeof(byte_range) + names_.size() +
                                  (pending ? 0 : name.size());
                    if (needed > lim.metadata || extents_.size() >= lim.records)
                        return fail(capacity_exceeded, operation::directory, at);
                    if (!pending) {
                        if (names_.size() + name.size() > lim.names || rows_[dir].depth >= lim.depth)
                            return fail(capacity_exceeded, operation::directory, at);
                        rows_.push_back({0, unsigned(extents_.size()), 0, unsigned(names_.size()),
                                         unsigned(name.size()), dir, rec.flags & 127u, 0, 0, rows_[dir].depth + 1,
                                         rec.attributes});
                        names_.append(name);
                        ++rows_[dir].children;
                    } else if (name != this->name(unsigned(rows_.size() - 1)) ||
                               (rec.flags & 127u) != rows_.back().flags)
                        return bad;
                    auto &row = rows_.back();
                    if (rec.extent.length > volume_ - row.length)
                        return fail(invalid_extent, operation::directory, at);
                    row.length += rec.extent.length;
                    ++row.extent_count;
                    extents_.push_back(rec.extent);
                    pending = rec.flags & 128;
                }
            }
            if (pending || special != 2)
                return fail(invalid_record, operation::directory, range.begin);
        }
        return {};
    }

  public:
    static result<iso9660> mount(const disc &d, limits lim = {}, trace log = {}, reader_stats *stats = nullptr,
                                 std::pmr::memory_resource &memory = *std::pmr::get_default_resource(),
                                 mount_options options = {}) {
        iso9660 fs(memory);
        fs.options_ = options;
        fs.media_ = d;
        fs.input_ = d.logical();
        auto built = fs.build(lim);
        if (built)
            built = fs.build_index(lim);
        if (!built) {
            if (stats)
                ++stats->validation_failures;
            auto reason = built.error().code;
            auto kind = reason == error_code::capacity_exceeded     ? event_kind::capacity
                        : reason == error_code::unsupported_feature ? event_kind::unsupported
                                                                    : event_kind::invalid;
            log.on_trace({kind, built.error().at});
            return std::unexpected(built.error());
        }
        if (stats) {
            stats->indexed_records = fs.rows_.size();
            stats->metadata_bytes = fs.storage();
        }
        log.on_trace({event_kind::mounted, fs.rows_.size()});
        return fs;
    }
    static result<iso9660> mount_indexed(const disc &d, mount_options options, limits lim = {},
                                         reader_stats *stats = nullptr) {
        return mount(d, lim, {}, stats, *std::pmr::get_default_resource(), options);
    }
    size volume_bytes() const noexcept { return volume_; }
    result<std::array<std::byte, 2048>> descriptor() const { return input_.load<2048>(primary_); }
    const disc &media() const noexcept { return media_; }
    size index_bytes() const noexcept { return index_.size() * sizeof(lookup_entry) + map_.storage_bytes(); }
    size hash_bytes() const noexcept { return map_.storage_bytes(); }
    std::string_view label() const noexcept { return label_; }
    std::span<const file_record> records() const noexcept { return rows_; }
    std::string_view name(unsigned i) const noexcept {
        if (i >= rows_.size())
            return {};
        auto &r = rows_[i];
        return {names_.data() + r.name_offset, r.name_length};
    }
    result<file_record> stat(file_id id) const noexcept {
        if (id.generation != generation_ || id.slot >= rows_.size())
            return fail(error_code::stale_handle, operation::lookup);
        return rows_[id.slot];
    }
    file_id id(unsigned i) const noexcept { return {i, generation_}; }
    result<std::span<const byte_range>> extents(file_id h) const noexcept {
        auto r = stat(h)??;
        return std::span<const byte_range>(extents_).subspan(r.first_extent, r.extent_count);
    }

  private:
    result<unsigned> child(unsigned parent, std::string_view part, size hash) const noexcept {
        auto &r = rows_[parent];
        unsigned found = 0;
        run candidates{r.first_child, r.children};
        key k{parent, hash & options_.hash_mask};
        if (options_.lookup == lookup_policy::hashed)
            candidates = map_.find_or(k, {});
        for (unsigned n = candidates.first; n < candidates.first + candidates.count; ++n) {
            unsigned j = options_.lookup == lookup_policy::linear ? n : index_[n].record;
            if (!detail::iso_match(part, name(j)))
                continue;
            if (found)
                return fail(error_code::ambiguous_name, operation::lookup);
            found = j;
        }
        if (!found)
            return fail(error_code::not_found, operation::lookup);
        return found;
    }

  public:
    [[=hoshino::hot]] result<file_id> find(std::string_view path) const noexcept {
        if (rows_.empty())
            return fail(error_code::stale_handle, operation::lookup);
        if (path.contains(char{}))
            return fail(error_code::invalid_path, operation::lookup);
        unsigned i = 0;
        while (!path.empty()) {
            auto part = detail::component(path);
            if (part.empty() || part == ".")
                continue;
            if (part == "..")
                return fail(error_code::invalid_path, operation::lookup);
            i = child(i, part, options_.lookup == lookup_policy::linear ? 0 : detail::path_key(part))??;
        }
        return id(i);
    }
    template <fixed_path S> [[=hoshino::hot]] result<file_id> find(const prepared_path<S> &) const noexcept {
        if (rows_.empty())
            return fail(error_code::stale_handle, operation::lookup);
        constexpr auto &p = iso_path<S>;
        unsigned i = 0;
        for (unsigned j = 0; j < p.count; ++j)
            i = child(i, p.name(j), p.parts[j].key)??;
        return id(i);
    }
    template <fixed_path... S>
    result<std::array<file_id, sizeof...(S)>> resolve(asset_paths<S...>) const noexcept {
        std::array<file_id, sizeof...(S)> out{};
        unsigned n = 0;
        result<void> status{};
        auto one = [&](auto &path) {
            if (!status)
                return;
            auto h = find(path);
            if (!h) {
                auto e = h.error();
                e.record = n;
                status = std::unexpected(e);
                return;
            }
            if (rows_[h->slot].directory()) {
                status = fail(error_code::invalid_argument, operation::lookup, 0, 0, 0, n);
                return;
            }
            out[n++] = *h;
        };
        (one(iso_path<S>), ...);
        status??;
        return out;
    }
    result<source> open(file_id h) const {
        auto r = stat(h)??;
        if (r.directory())
            return fail(error_code::invalid_argument, operation::lookup);
        auto pieces = extents(h)??;
        if (pieces.size() == 1)
            return input_.subrange(pieces.front());
        auto c = std::make_shared<detail::chain>();
        c->input = input_;
        c->ranges.assign(pieces.begin(), pieces.end());
        return source(c, r.length);
    }
};
}
