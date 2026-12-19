export module reisa:table;
import std;
import hoshino;
import :core;
import :meta;

export namespace reisa {
#ifdef REISA_WIDE_COMPONENTS
inline constexpr std::uint32_t max_components = 512;
#else
inline constexpr std::uint32_t max_components = 256;
#endif

// One bit per component id.
using component_mask = hoshino::bitset<max_components>;

// A component's id in its world: static components first (schema order), then runtime ones
// (:dynamic). World::id<T> is the id of a static component.
struct component_id {
    std::uint32_t value = ~0u;
    constexpr bool operator==(const component_id &) const noexcept = default;
};

struct store_options {
    std::uint32_t capacity = 1u << 20; // rows per table (the world's entity capacity)
    std::uint32_t max_tables = 1024;   // archetypes
    std::uint32_t chunk_bytes = 16u * 1024u;
    std::size_t large_granule = 0; // table reservations in 2 MiB large-page granules
};

struct location {
    std::uint32_t table = 0;
    std::uint32_t row = 0;
};

// The hot record of one table: everything a query or a random access reads.
struct alignas(64) table_header {
    std::byte *base = nullptr;   // chunk 0
    std::uint32_t rows = 0;      // live rows
    std::uint32_t shift = 0;     // log2(rows per chunk)
    std::uint32_t stride = 0;    // bytes per chunk
    std::uint32_t chunk_count = 0;
    std::uint32_t component_count = 0;
    std::uint32_t id = 0;
    std::uint32_t entity_offset = 0; // bytes before the entity column (0: the column opens the chunk)
    struct edge {
        std::uint32_t key = 0;
        std::uint32_t to = 0;
    };
    std::array<edge, 3> edges{};
    bool tracks_rows = false;
};
static_assert(fits_cache_line<table_header>);

class table_store {
public:
    static constexpr std::uint32_t absent = ~0u;

    table_store() = default;
    table_store(table_store &&) noexcept = default;
    table_store &operator=(table_store &&) noexcept = default;

    inline static result<table_store> open(std::span<const component_info> components, store_options options) noexcept {
        if (components.size() > max_components || options.max_tables == 0 || options.max_tables > (1u << 28) || options.capacity == 0)
            return std::unexpected(error::invalid_argument);
        table_store s;
        s.options_ = options;
        s.components_ = components;
        s.component_total_ = static_cast<std::uint32_t>(components.size());
        s.headers_ = slab<table_header>::open(options.max_tables, 0)??;
        s.masks_ = slab<component_mask>::open(options.max_tables, 1)??;
        s.offsets_ = slab<std::uint32_t>::open(std::size_t{options.max_tables} * std::max(1u, s.component_total_), 2)??;
        s.tick_slots_ = slab<std::uint32_t>::open(std::size_t{options.max_tables} * std::max(1u, s.component_total_), 4)??;
        // The reservations are owned by an array made here, at open(); nothing allocates later.
        s.storage_ = make_array<reservation>(options.max_tables)??;
        s.ticks_ = make_array<slab<std::uint32_t>>(options.max_tables)??;
        if (auto map = decltype(s.by_mask_)::open(options.max_tables)) s.by_mask_ = std::move(*map);
        else return std::unexpected(error::reserve_failed);
        if (auto map = decltype(s.transitions_)::open(options.max_tables * 8u)) s.transitions_ = std::move(*map);
        else return std::unexpected(error::reserve_failed);
        s.create_table(component_mask{})??;
        return s;
    }

    inline std::uint32_t table_count() const noexcept { return count_; }
    inline const table_header &header(std::uint32_t t) const noexcept { return headers_[t]; }
    inline const component_mask &mask(std::uint32_t t) const noexcept { return masks_[t]; }
    // Byte offset of component `c`'s region inside each chunk of table `t`, or `absent`.
    inline std::uint32_t offset(std::uint32_t t, std::uint32_t c) const noexcept {
        return offsets_[std::size_t{t} * component_total_ + c];
    }
    inline const component_info &component(std::uint32_t c) const noexcept { return components_[c]; }
    // Ids the store was opened with (static components plus the runtime reserve).
    inline std::uint32_t component_total() const noexcept { return component_total_; }
    inline const store_options &options() const noexcept { return options_; }

    inline std::byte *chunk(std::uint32_t t, std::uint32_t c) const noexcept {
        const table_header &h = headers_[t];
        return h.base + std::size_t{c} * h.stride;
    }
    inline entity *entities(std::uint32_t t, std::uint32_t c) const noexcept {
        return reinterpret_cast<entity *>(chunk(t, c) + headers_[t].entity_offset);
    }

    // The (added, changed) ticks of component `comp` in chunk `c` of table `t` (comp must be in t).
    inline std::uint32_t *ticks(std::uint32_t t, std::uint32_t c, std::uint32_t comp) const noexcept {
        const table_header &h = headers_[t];
        return ticks_[t].data() +
               2 * (std::size_t{c} * h.component_count + tick_slots_[std::size_t{t} * component_total_ + comp]);
    }
    inline std::uint32_t added_tick(std::uint32_t t, std::uint32_t c, std::uint32_t comp) const noexcept {
        return ticks(t, c, comp)[0];
    }
    inline std::uint32_t changed_tick(std::uint32_t t, std::uint32_t c, std::uint32_t comp) const noexcept {
        return ticks(t, c, comp)[1];
    }
    inline void stamp_changed(std::uint32_t t, std::uint32_t c, std::uint32_t comp, std::uint32_t tick) const noexcept {
        ticks(t, c, comp)[1] = tick;
    }
    inline void stamp_added(std::uint32_t t, std::uint32_t c, std::uint32_t comp, std::uint32_t tick) const noexcept {
        std::uint32_t *k = ticks(t, c, comp);
        k[0] = tick;
        k[1] = tick;
    }
    // track_rows (:meta): the per-row changed ticks of `comp` in chunk c, a column of 1 << shift u32
    // placed right after the component's region (create_table). Rows of fresh chunks read 0.
    static inline std::size_t region_bytes(const component_info &ci, std::uint32_t rows) noexcept {
        return ci.empty ? 0 : (std::size_t{rows} * ci.row_bytes + cache_line - 1) / cache_line * cache_line;
    }
    inline std::uint32_t *row_ticks(std::uint32_t t, std::uint32_t c, std::uint32_t comp) const noexcept {
        const table_header &h = headers_[t];
        return reinterpret_cast<std::uint32_t *>(h.base + std::size_t{c} * h.stride + offset(t, comp) +
                                                 region_bytes(components_[comp], 1u << h.shift));
    }
    inline void stamp_row(std::uint32_t t, std::uint32_t row, std::uint32_t comp, std::uint32_t tick) const noexcept {
        const table_header &h = headers_[t];
        row_ticks(t, row >> h.shift, comp)[row & ((1u << h.shift) - 1)] = tick;
    }
    inline entity entity_at(std::uint32_t t, std::uint32_t row) const noexcept {
        const table_header &h = headers_[t];
        return entities(t, row >> h.shift)[row & ((1u << h.shift) - 1)];
    }
    // Address of field `f` of component `c` at `row` of table `t` (the component must be present).
    inline std::byte *field(std::uint32_t t, std::uint32_t row, std::uint32_t c, std::uint32_t f) const noexcept {
        const table_header &h = headers_[t];
        return chunk(t, row >> h.shift) + offset(t, c) +
               field_address(components_[c], f, row & ((1u << h.shift) - 1), 1u << h.shift);
    }

    inline bool known(const component_mask &mask) const noexcept { return by_mask_.find(mask) != nullptr; }

    // The table for `mask`, created when new.
    inline result<std::uint32_t> find_or_create(const component_mask &mask) noexcept {
        if (const std::uint32_t *t = by_mask_.find(mask))
            return *t;
        return create_table(mask);
    }

    // Records the edge a -> b when b's mask is a's plus exactly one component (declared archetypes);
    // otherwise nothing.
    inline void link(std::uint32_t a, std::uint32_t b) noexcept {
        if (a == b)
            return;
        std::uint32_t added = ~0u, diff = 0;
        for (std::size_t w = 0; w < masks_[a].words.size(); ++w) {
            const std::uint64_t x = masks_[a].words[w] ^ masks_[b].words[w];
            diff += static_cast<std::uint32_t>(std::popcount(x));
            if (x != 0)
                added = static_cast<std::uint32_t>(w * 64 + std::countr_zero(x));
        }
        if (diff != 1 || !masks_[b].test(added))
            return;
        (void)transitions_.insert((std::uint64_t{a} << 32) | (std::uint64_t{added} << 1) | 1u, b);
        (void)transitions_.insert((std::uint64_t{b} << 32) | (std::uint64_t{added} << 1), a);
    }

    // The table reached from `t` by adding (add = true) or removing component `c`; cached.
    inline result<std::uint32_t> neighbour(std::uint32_t t, std::uint32_t c, bool add) noexcept {
        const std::uint32_t edge_key = ((c << 1) | (add ? 1u : 0u)) + 1u;
        table_header::edge &slot = headers_[t].edges[c % 3];
        if (slot.key == edge_key) [[likely]]
            return slot.to;
        // Cached edges always change membership. Reject no-ops before
        // admitting a new edge, otherwise a table could move onto itself.
        if (masks_[t].test(c)==add)
            return std::unexpected(add ? error::already_present : error::component_missing);
        const std::uint64_t key = (std::uint64_t{t} << 32) | (std::uint64_t{c} << 1) | (add ? 1u : 0u);
        if (const std::uint32_t *n = transitions_.find(key)) {
            slot = {edge_key, *n};
            return *n;
        }
        component_mask m = masks_[t];
        if (add)
            m.set(c);
        else
            m.reset(c);
        auto n = find_or_create(m);
        if (n) {
            (void)transitions_.insert(key, *n); // a full cache only costs the map lookup next time
            headers_[t].edges[c % 3] = {edge_key, *n}; // create_table may have grown headers_: re-index
        }
        return n;
    }

    // Appends a row holding `e` (components zeroed or left as the previous occupant's bytes: the
    // caller writes them). Returns the row.
    inline result<std::uint32_t> append(std::uint32_t t, entity e) noexcept {
        table_header &h = headers_[t];
        if (h.rows == options_.capacity)
            return std::unexpected(error::capacity_exhausted);
        const std::uint32_t row = h.rows;
        const std::uint32_t c = row >> h.shift;
        if (c == h.chunk_count) {
            storage_[t].ensure(std::size_t{c + 1} * h.stride)??;
            ticks_[t].ensure(std::size_t{c + 1} * h.component_count * 2)??;
            ++h.chunk_count;
        }
        if ((row & ((1u << h.shift) - 1)) == 0 && h.component_count)
            std::fill_n(ticks_[t].data() + std::size_t{c} * h.component_count * 2, h.component_count * 2, 0u);
        if (h.tracks_rows)
            for (std::uint32_t k = 0; k < component_total_; ++k)
                if (components_[k].track_rows && masks_[t].test(k)) stamp_row(t, row, k, 0);
        entities(t, c)[row & ((1u << h.shift) - 1)] = e;
        ++h.rows;
        return row;
    }

    [[gnu::always_inline]] inline entity erase(std::uint32_t t, std::uint32_t row) noexcept {
        table_header &h = headers_[t];
        const std::uint32_t last = h.rows - 1;
        entity moved = entity::null();
        if (row != last) {
            moved = entity_at(t, last);
            copy_row(t, last, t, row, masks_[t]);
            set_entity(t, row, moved);
        }
        --h.rows;
        return moved;
    }

    // A single component changes, so the smaller archetype is exactly the
    // intersection. The caller already validated the entity and its location.
    struct moved_row {
        location to;
        entity filled;
    };
    inline result<moved_row> transition(entity e, location from, std::uint32_t c, bool add) noexcept {
        auto dst = neighbour(from.table,c,add)??;
        auto to = append(dst, e)??;
        copy_row(from.table,from.row,dst,to,masks_[add ? from.table : dst]);
        return moved_row{{dst,to},erase(from.table,from.row)};
    }

    template<class Rank> inline void rebase_ticks(Rank rank) noexcept {
        for (std::uint32_t t = 0; t < count_; ++t) {
            const auto &h = headers_[t];
            for (std::uint32_t c = 0; c < h.chunk_count; ++c) {
                for (std::uint32_t k = 0; k < component_total_; ++k) {
                    if (!masks_[t].test(k) || !components_[k].track_changes) continue;
                    auto *pair = ticks(t, c, k);
                    pair[0] = rank(pair[0]);
                    pair[1] = rank(pair[1]);
                    if (components_[k].track_rows) {
                        auto *rows = row_ticks(t, c, k);
                        for (std::uint32_t i = 0; i < (1u << h.shift); ++i) rows[i] = rank(rows[i]);
                    }
                }
            }
        }
    }

    // Drops every row of every table; chunks stay committed for reuse.
    inline void clear() noexcept {
        for (std::uint32_t t = 0; t < count_; ++t)
            headers_[t].rows = 0;
    }

    template <class V> inline void visit_state(this auto &self, V &v, std::uint32_t defined) {
        std::uint32_t n = self.count_;
        v.state(n);
        if constexpr (V::restoring) if (!n || n > self.options_.max_tables || v.failed) return v.fail();
        for (std::uint32_t t = 0; t < n; ++t) {
            component_mask mask = t < self.count_ ? self.masks_[t] : component_mask{};
            v.state(mask);
            if constexpr (V::restoring) {
                if (v.failed || (!t && mask != component_mask{})) return v.fail();
                for (std::uint32_t k = 0; k < max_components; ++k)
                    if (mask.test(k) && (k >= defined || self.components_[k].storage != backend_kind::table))
                        return v.fail();
                for (std::uint32_t previous = 0; previous < t; ++previous)
                    if (self.masks_[previous] == mask) return v.fail();
                if (t >= self.count_ || !(self.masks_[t] == mask) ||
                    !self.layout_matches(t, mask)) {
                    self.truncate(t);
                    if (!self.create_table(mask)) {
                        v.fail();
                        return;
                    }
                }
            }
            auto &h = self.headers_[t];
            v.state(h.rows);
            const std::uint32_t needed = h.rows ? ((h.rows - 1) >> h.shift) + 1 : 0;
            if constexpr (V::restoring) {
                if (h.rows > self.options_.capacity || !self.storage_[t].ensure(std::size_t{needed} * h.stride) ||
                    !self.ticks_[t].ensure(std::max<std::size_t>(1, std::size_t{needed} * h.component_count * 2))) {
                    v.fail();
                    return;
                }
                if (h.chunk_count > needed)
                    std::memset(self.ticks_[t].data() + std::size_t{needed} * h.component_count * 2, 0,
                                std::size_t{h.chunk_count - needed} * h.component_count * 2 * sizeof(std::uint32_t));
                h.chunk_count = std::max(h.chunk_count, needed);
            }
            const std::uint32_t full = h.rows >> h.shift;
            v.state_span(h.base, std::size_t{full} * h.stride);
            if (const std::uint32_t partial = h.rows & ((1u << h.shift) - 1); partial != 0)
                self.visit_rows(v, t, full, partial);
            v.state_span(self.ticks_[t].data(), std::size_t{needed} * h.component_count * 2);
        }
        if constexpr (V::restoring)
            self.truncate(n);
    }

    // Committed table bytes backed by large pages.
    inline std::size_t large_bytes() const noexcept {
        std::size_t n = 0;
        for (std::uint32_t t = 0; t < count_; ++t)
            n += storage_[t].large_bytes();
        return n;
    }

    // Committed bytes over all tables (footprint audits).
    inline std::size_t committed_bytes() const noexcept {
        std::size_t n = 0;
        for (std::uint32_t t = 0; t < count_; ++t)
            n += storage_[t].committed();
        return n;
    }

private:
    inline void set_entity(std::uint32_t t, std::uint32_t row, entity e) noexcept {
        const table_header &h = headers_[t];
        entities(t, row >> h.shift)[row & ((1u << h.shift) - 1)] = e;
    }

    inline void copy_row(std::uint32_t st, std::uint32_t sr, std::uint32_t dt, std::uint32_t dr,
                         const component_mask &which) noexcept {
        const table_header &hs = headers_[st];
        const table_header &hd = headers_[dt];
        const std::uint32_t s_rows = 1u << hs.shift, d_rows = 1u << hd.shift;
        const std::uint32_t s_chunk = sr >> hs.shift, d_chunk = dr >> hd.shift;
        const std::uint32_t si = sr & (s_rows - 1), di = dr & (d_rows - 1);
        const std::byte *const sb = hs.base + std::size_t{s_chunk} * hs.stride;
        std::byte *const db = hd.base + std::size_t{d_chunk} * hd.stride;
        const std::uint32_t *const s_off = offsets_.data() + std::size_t{st} * component_total_;
        const std::uint32_t *const d_off = offsets_.data() + std::size_t{dt} * component_total_;
        for (std::size_t w = 0; w < which.words.size(); ++w) {
            for (std::uint64_t bits = which.words[w]; bits != 0; bits &= bits - 1) {
                const auto c = static_cast<std::uint32_t>(w * 64 + std::countr_zero(bits));
                const component_info &ci = components_[c];
                if (ci.track_changes) {
                    const std::uint32_t *from = ticks(st, s_chunk, c);
                    std::uint32_t *to = ticks(dt, d_chunk, c);
                    to[0] = std::max(to[0], from[0]);
                    to[1] = std::max(to[1], from[1]);
                }
                if (ci.track_rows) // the row's tick moves with it (the hidden column after the region)
                    reinterpret_cast<std::uint32_t *>(db + d_off[c] + region_bytes(ci, d_rows))[di] =
                        reinterpret_cast<const std::uint32_t *>(sb + s_off[c] + region_bytes(ci, s_rows))[si];
                if (ci.empty)
                    continue;
                const std::byte *src = sb + s_off[c];
                std::byte *dst = db + d_off[c];
                if (ci.kind == layout::aos) {
                    hoshino::copy_bytes_avx512(dst + std::size_t{di} * ci.size, src + std::size_t{si} * ci.size, ci.size);
                    continue;
                }
                for (std::uint32_t f = 0; f < ci.field_count; ++f)
                    hoshino::copy_bytes_avx512(dst + field_address(ci, f, di, d_rows), src + field_address(ci, f, si, s_rows), ci.fields[f].size);
            }
        }
    }

    template <class V> inline void visit_rows(this auto &self, V &v, std::uint32_t t, std::uint32_t c, std::uint32_t count) {
        const auto &h = self.headers_[t];
        const std::uint32_t first = c << h.shift;
        v.state_span(self.entities(t, c), count);
        const component_mask &m = self.masks_[t];
        for (std::size_t w = 0; w < m.words.size(); ++w) {
            for (std::uint64_t bits = m.words[w]; bits != 0; bits &= bits - 1) {
                const auto k = static_cast<std::uint32_t>(w * 64 + std::countr_zero(bits));
                const component_info &ci = self.components_[k];
                if (ci.track_rows)
                    v.state_span(self.row_ticks(t, c, k), count);
                if (ci.empty)
                    continue;
                if (ci.kind == layout::aos) {
                    v.state_span(self.field(t, first, k, 0) - ci.fields[0].offset, std::size_t{count} * ci.size);
                } else if (ci.kind == layout::soa) {
                    for (std::uint32_t f = 0; f < ci.field_count; ++f)
                        v.state_span(self.field(t, first, k, f), std::size_t{count} * ci.fields[f].size);
                } else if (ci.kind == layout::split) {
                    // The hot rows (their alignment padding is never written, so it stays zero),
                    // then each cold column's prefix.
                    v.state_span(self.chunk(t, c) + self.offset(t, k), std::size_t{count} * ci.hot_size);
                    for (std::uint32_t f = 0; f < ci.field_count; ++f)
                        if (ci.fields[f].cold)
                            v.state_span(self.field(t, first, k, f), std::size_t{count} * ci.fields[f].size);
                } else {
                    const std::uint32_t blocks = count / aosoa_block;
                    v.state_span(self.chunk(t, c) + self.offset(t, k), std::size_t{blocks} * aosoa_block * ci.size);
                    if (const std::uint32_t rest = count % aosoa_block; rest != 0)
                        for (std::uint32_t f = 0; f < ci.field_count; ++f)
                            v.state_span(self.field(t, first + blocks * aosoa_block, k, f), std::size_t{rest} * ci.fields[f].size);
                }
            }
        }
    }

    // Keeps tables [0, n) and forgets the rest (restore). Their reservations stay owned and are
    // replaced if a table is created at that index again.
    inline void truncate(std::uint32_t n) noexcept {
        if (n >= count_)
            return;
        count_ = n;
        by_mask_.clear();
        for (std::uint32_t t = 0; t < count_; ++t) {
            (void)by_mask_.insert(masks_[t], t);
            headers_[t].edges = {}; // edges may name dropped tables
        }
        transitions_.clear();
    }

    static constexpr std::size_t align(std::size_t n) noexcept {
        return (n + cache_line - 1) / cache_line * cache_line;
    }
    inline std::size_t chunk_size(const component_mask &mask, std::uint32_t rows, bool hot_only = false) const noexcept {
        std::size_t n = align(std::size_t{rows} * sizeof(entity));
        for (std::uint32_t c = 0; c < component_total_; ++c)
            if (mask.test(c)) {
                const component_info &ci = components_[c];
                n += (hot_only && ci.kind == layout::split ? align(std::size_t{rows} * ci.hot_size) : region_bytes(ci, rows)) +
                     (ci.track_rows ? align(std::size_t{rows} * 4) : 0);
            }
        return n;
    }

    // Runtime definitions may exchange widths while preserving the total stride.
    inline bool layout_matches(std::uint32_t t, const component_mask &mask) const noexcept {
        const auto rows = 1u << headers_[t].shift;
        if (chunk_size(mask, rows) != headers_[t].stride) return false;
        std::size_t at = align(std::size_t{rows} * sizeof(entity));
        for (std::uint32_t c = 0; c < component_total_; ++c) {
            if (!mask.test(c)) continue;
            if (offset(t, c) != at) return false;
            at += region_bytes(components_[c], rows);
            if (components_[c].track_rows) at += align(std::size_t{rows} * 4);
        }
        return true;
    }

    inline result<std::uint32_t> create_table(const component_mask &mask) noexcept {
        if (count_ == options_.max_tables)
            return std::unexpected(error::capacity_exhausted);
        const std::uint32_t t = count_;
        headers_.ensure(t + 1)??;
        masks_.ensure(t + 1)??;
        offsets_.ensure(std::size_t{t + 1} * std::max(1u, component_total_))??;
        tick_slots_.ensure(std::size_t{t + 1} * std::max(1u, component_total_))??;

        std::uint32_t shift = 4;
        while (shift < 16 && chunk_size(mask, 1u << (shift + 1), true) <= options_.chunk_bytes)
            ++shift;
        const std::uint32_t rows = 1u << shift;
        const auto bytes = chunk_size(mask, rows);
        if (bytes > std::numeric_limits<std::uint32_t>::max()) return std::unexpected(error::capacity_exhausted);
        const auto stride = static_cast<std::uint32_t>(bytes);
        const std::size_t chunks = (std::size_t{options_.capacity} + rows - 1) / rows;
        auto res = reservation::open_aligned(chunks * stride, options_.large_granule)??;

        std::uint32_t at = static_cast<std::uint32_t>(align(std::size_t{rows} * sizeof(entity)));
        bool tracks_rows = false;
        std::uint32_t present = 0;
        for (std::uint32_t c = 0; c < component_total_; ++c) {
            std::uint32_t off = absent;
            tick_slots_[std::size_t{t} * component_total_ + c] = mask.test(c) ? present : absent;
            if (mask.test(c)) {
                ++present;
                tracks_rows |= components_[c].track_rows;
                off = at;
                at += static_cast<std::uint32_t>(region_bytes(components_[c], rows));
                if (components_[c].track_rows) // the row-tick column (row_ticks)
                    at += static_cast<std::uint32_t>(align(std::size_t{rows} * 4));
            }
            offsets_[std::size_t{t} * component_total_ + c] = off;
        }
        std::uint32_t present_total = 0;
        for (std::uint32_t c = 0; c < component_total_; ++c)
            present_total += mask.test(c);
        ticks_[t] = slab<std::uint32_t>::open(std::max<std::size_t>(1, chunks * present_total * 2), 6)??;
        storage_[t] = std::move(res);
        headers_[t] = table_header{.base = storage_[t].data(), .rows = 0, .shift = shift, .stride = stride,
                                   .chunk_count = 0, .component_count = present, .id = t, .entity_offset = 0,
                                   .tracks_rows = tracks_rows};
        masks_[t] = mask;
        if (!by_mask_.insert(mask, t))
            return std::unexpected(error::capacity_exhausted);
        ++count_;
        return t;
    }

    store_options options_{};
    std::span<const component_info> components_;
    std::uint32_t component_total_ = 0;
    std::uint32_t count_ = 0;
    slab<table_header> headers_;
    slab<component_mask> masks_;
    slab<std::uint32_t> offsets_;
    slab<std::uint32_t> tick_slots_;
    startup_array<reservation> storage_;
    mutable startup_array<slab<std::uint32_t>> ticks_; // Local query stamps also advance on const table views.
    hoshino::bounded_map<component_mask, std::uint32_t> by_mask_;
    hoshino::bounded_map<std::uint64_t, std::uint32_t> transitions_;
};
// Run the same policies after the private row-copy helpers have bodies.
consteval {
    hoshino::hot.on_function_defined(^^table_store::erase);
    hoshino::hot.on_function_defined(^^table_store::transition);
}

}
