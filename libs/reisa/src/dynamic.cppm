export module reisa:dynamic;
import std;
import :core;
import :meta;
import :table;
import :sparse_set;
import :query;
import :trace;

export namespace reisa {
struct field_desc {
    std::string_view name;
    field_kind kind = field_kind::bytes;
    std::uint32_t offset = 0;
    std::uint32_t size = 0; // bytes fields only
};

inline constexpr std::size_t max_component_name = 31;
inline constexpr std::size_t max_field_name = 15;
inline constexpr std::uint32_t max_dynamic_terms = 16;

struct component_desc {
    std::string_view name;
    std::uint32_t size = 0;
    std::uint32_t align = 1;
    std::span<const field_desc> fields{};
    layout kind = layout::aos;                      // aos, soa or aosoa (table storage)
    backend_kind storage = backend_kind::table;     // table or sparse_set
    bool track_changes = false;                     // table storage: changed/added filters
};

// Own the term IDs so a braced initializer cannot leave a dangling span.
struct id_list {
    std::inplace_vector<component_id, max_dynamic_terms> ids;
    bool overflow = false; // more ids were given than fit; the query is refused

    constexpr id_list() noexcept = default;
    constexpr id_list(std::initializer_list<component_id> l) noexcept { append(l); }
    constexpr id_list(std::span<const component_id> s) noexcept { append(s); }
    constexpr auto begin() const noexcept { return ids.begin(); }
    constexpr auto end() const noexcept { return ids.end(); }
    constexpr std::size_t size() const noexcept { return ids.size(); }

private:
    template <class R> constexpr void append(const R &r) noexcept {
        for (component_id id : r)
            if (!ids.try_push_back(id)) {
                overflow = true;
                return;
            }
    }
};

struct dynamic_query_desc {
    id_list write{};
    id_list read{};
    id_list with{};
    id_list without{};
    // Chunk filters on track_changes components: written / added since this query's
    // previous run.
    id_list changed{};
    id_list added{};
};

// The hashed record of one runtime component: padding-free, so it goes into world_hash as is.
struct dynamic_layout {
    std::array<char, max_component_name + 1> name{};
    std::uint32_t size = 0;
    std::uint32_t align = 1;
    std::uint32_t kind = 0;
    std::uint32_t storage = 0; // 0 table, 1 sparse_set
    std::uint32_t flags = 0;   // bit 0: track_changes
    std::uint32_t field_count = 0;
    std::array<std::uint32_t, max_fields> offset{};
    std::array<std::uint32_t, max_fields> bytes{};
    std::array<std::uint32_t, max_fields> type{}; // field_kind
};
static_assert(std::has_unique_object_representations_v<dynamic_layout>);
// Field names: tooling metadata, saved but not hashed.
struct dynamic_names {
    std::array<std::array<char, max_field_name + 1>, max_fields> field{};
};

// One chunk of a runtime query's matches. Term k is the k-th data term (writes first, then reads,
// each in descriptor order).
class dynamic_chunk {
public:
    inline std::size_t size() const noexcept { return count_; }
    inline std::span<const entity> entities() const noexcept { return {entities_, count_}; }
    inline std::uint32_t terms() const noexcept { return terms_; }
    inline bool writable(std::uint32_t k) const noexcept { return (write_mask_ >> k) & 1u; }
    inline const component_info &info(std::uint32_t k) const noexcept { return *info_[k]; }

    template <class T>
    inline std::span<T> column(std::uint32_t k, std::uint32_t f = 0) const noexcept
        pre(k < terms_) pre(f < info_[k]->field_count)
        pre(info_[k]->kind == layout::soa || info_[k]->kind == layout::aosoa ||
            (info_[k]->kind == layout::split && info_[k]->fields[f].cold))
        pre(sizeof(T) == info_[k]->fields[f].size) pre(std::is_const_v<T> || ((write_mask_ >> k) & 1u)) {
        const component_info &ci = *info_[k];
        std::byte *base = chunk_ + offset_[k];
        if (ci.kind == layout::split)
            return {reinterpret_cast<T *>(base + std::size_t{ci.hot_size + ci.fields[f].prefix} * rows_) + first_, count_};
        if (ci.kind == layout::aosoa)
            return {reinterpret_cast<T *>(base + std::size_t{first_ / aosoa_block} * aosoa_block * ci.size +
                                          std::size_t{ci.fields[f].prefix} * aosoa_block) +
                        first_ % aosoa_block,
                    count_};
        return {reinterpret_cast<T *>(base + std::size_t{ci.fields[f].prefix} * rows_) + first_, count_};
    }
    // The rows of aos term k as T (sizeof(T) == the component's size).
    template <class T>
    inline std::span<T> rows(std::uint32_t k) const noexcept
        pre(k < terms_) pre(info_[k]->kind == layout::aos) pre(sizeof(T) == info_[k]->size)
        pre(std::is_const_v<T> || ((write_mask_ >> k) & 1u)) {
        return {reinterpret_cast<T *>(chunk_ + offset_[k]) + first_, count_};
    }
    // The hot rows of split term k as T: a struct of the component's hot fields in declaration
    // order, packed with their alignment (sizeof(T) == info(k).hot_size). Cold fields: column().
    template <class T>
    inline std::span<T> hot_rows(std::uint32_t k) const noexcept
        pre(k < terms_) pre(info_[k]->kind == layout::split) pre(sizeof(T) == info_[k]->hot_size)
        pre(std::is_const_v<T> || ((write_mask_ >> k) & 1u)) {
        return {reinterpret_cast<T *>(chunk_ + offset_[k]) + first_, count_};
    }
    inline std::byte *data(std::uint32_t k) const noexcept pre(k < terms_) { return chunk_ + offset_[k]; }
    inline std::uint32_t capacity() const noexcept { return rows_; }
    inline std::uint32_t first() const noexcept { return first_; }

private:
    template <class> friend class dynamic_query;
    std::byte *chunk_ = nullptr;
    const entity *entities_ = nullptr;
    std::uint32_t count_ = 0;
    std::uint32_t first_ = 0; // first row of this call within the chunk (aosoa blocks)
    std::uint32_t rows_ = 0;
    std::uint32_t terms_ = 0;
    std::uint32_t write_mask_ = 0;
    std::array<std::uint32_t, max_dynamic_terms> offset_{};
    std::array<const component_info *, max_dynamic_terms> info_{};
};
}

namespace reisa::detail {
inline bool copy_name(std::string_view s, std::span<char> out) noexcept {
    if (s.size() >= out.size())
        return false;
    std::ranges::fill(out, '\0');
    std::ranges::copy(s, out.begin());
    return true;
}
inline std::string_view name_view(std::span<const char> s) noexcept {
    return {s.data(), static_cast<std::size_t>(std::ranges::find(s, '\0') - s.begin())};
}

// The component_info of a validated layout (field prefixes in declaration = offset order).
inline component_info info_from(const dynamic_layout &l) noexcept {
    component_info ci{};
    ci.size = l.size;
    ci.align = l.align;
    ci.kind = static_cast<layout>(l.kind);
    ci.storage = l.storage == 1 ? backend_kind::sparse_set : backend_kind::table;
    ci.rule = inference_rule::table_default;
    ci.empty = l.size == 0;
    ci.row_bytes = l.size;
    ci.track_changes = (l.flags & 1u) != 0;
    ci.field_count = static_cast<std::uint8_t>(l.field_count);
    std::uint32_t prefix = 0;
    for (std::uint32_t f = 0; f < l.field_count; ++f) {
        ci.fields[f] = {l.offset[f], l.bytes[f], prefix};
        prefix += l.bytes[f];
    }
    return ci;
}

// The runtime descriptors of one world: `capacity` ids from `base` on.
class dynamic_registry {
public:
    dynamic_registry() = default;
    dynamic_registry(dynamic_registry &&) noexcept = default;
    dynamic_registry &operator=(dynamic_registry &&) noexcept = default;

    inline static result<dynamic_registry> open(std::uint32_t capacity, std::uint32_t base) noexcept {
        dynamic_registry r;
        r.capacity_ = capacity;
        r.base_ = base;
        r.layouts_ = make_array<dynamic_layout>(std::max(1u, capacity))??;
        r.names_ = make_array<dynamic_names>(std::max(1u, capacity))??;
        return r;
    }

    inline std::uint32_t base() const noexcept { return base_; }
    inline std::uint32_t count() const noexcept { return count_; }
    inline std::uint32_t capacity() const noexcept { return capacity_; }
    inline bool defined(component_id id) const noexcept { return id.value < base_ + count_; }
    inline bool runtime(component_id id) const noexcept { return id.value >= base_ && id.value < base_ + count_; }
    inline const dynamic_layout &layout_of(component_id id) const noexcept { return layouts_[id.value - base_]; }
    inline std::string_view field_name(component_id id, std::uint32_t f) const noexcept {
        return name_view(names_[id.value - base_].field[f]);
    }

    template <class Taken>
    inline result<component_id> define(const component_desc &d, std::span<component_info> infos, Taken &&taken) noexcept {
        if (count_ == capacity_)
            return std::unexpected(error::capacity_exhausted);
        dynamic_layout l{};
        dynamic_names n{};
        if (d.name.empty() || !copy_name(d.name, l.name) || taken(d.name))
            return std::unexpected(error::invalid_argument);
        if (d.align == 0 || !std::has_single_bit(d.align) || d.align > 64 || (d.size != 0 && d.size % d.align != 0))
            return std::unexpected(error::invalid_argument);
        if (d.kind != layout::aos && d.kind != layout::soa && d.kind != layout::aosoa)
            return std::unexpected(error::invalid_argument);
        if (d.storage != backend_kind::table && d.storage != backend_kind::sparse_set)
            return std::unexpected(error::invalid_argument);
        // A runtime sparse_set holds values (a tag is a table component); change ticks are per chunk.
        if (d.storage == backend_kind::sparse_set && (d.size == 0 || d.track_changes || d.kind != layout::aos))
            return std::unexpected(error::invalid_argument);
        if (d.fields.size() > max_fields || (d.size == 0 && !d.fields.empty()))
            return std::unexpected(error::invalid_argument);
        l.size = d.size;
        l.align = d.align;
        l.kind = static_cast<std::uint32_t>(d.kind);
        l.storage = d.storage == backend_kind::sparse_set ? 1u : 0u;
        l.flags = d.track_changes ? 1u : 0u;
        if (d.size != 0 && d.fields.empty()) {
            l.field_count = 1;
            l.bytes[0] = d.size;
            l.type[0] = static_cast<std::uint32_t>(field_kind::bytes);
        }
        std::uint32_t end = 0; // first byte past the previous field
        for (std::size_t f = 0; f < d.fields.size(); ++f) {
            const field_desc &fd = d.fields[f];
            const std::uint32_t natural = field_kind_size(fd.kind);
            const std::uint32_t bytes = natural != 0 ? natural : fd.size;
            if (bytes == 0 || (natural != 0 && fd.size != 0 && fd.size != natural) || fd.offset != end ||
                std::uint64_t{fd.offset} + bytes > d.size || (natural != 0 && (fd.offset % natural != 0 || natural > d.align)))
                return std::unexpected(error::invalid_argument);
            if (!copy_name(fd.name, n.field[f]))
                return std::unexpected(error::invalid_argument);
            l.offset[f] = fd.offset;
            l.bytes[f] = bytes;
            l.type[f] = static_cast<std::uint32_t>(fd.kind);
            end = fd.offset + bytes;
        }
        if (!d.fields.empty() && end != d.size)
            return std::unexpected(error::invalid_argument); // trailing padding
        if (!d.fields.empty())
            l.field_count = static_cast<std::uint32_t>(d.fields.size());
        const std::uint32_t k = count_++;
        layouts_[k] = l;
        names_[k] = n;
        infos[base_ + k] = info_from(l);
        return component_id{base_ + k};
    }

    inline std::optional<component_id> find(std::string_view name) const noexcept {
        for (std::uint32_t k = 0; k < count_; ++k)
            if (name_view(layouts_[k].name) == name)
                return component_id{base_ + k};
        return std::nullopt;
    }

    template <class V> inline void visit_state(this auto &self, V &v, auto infos) {
        std::uint32_t n = self.count_;
        v.state(n);
        if constexpr (V::restoring) {
            if (n > self.capacity_) {
                v.fail();
                return;
            }
            for (std::uint32_t k = n; k < self.count_; ++k)
                infos[self.base_ + k] = component_info{};
            self.count_ = n;
        }
        for (std::uint32_t k = 0; k < n; ++k) {
            v.state(self.layouts_[k]);
            v.local(self.names_[k]);
            if constexpr (V::restoring) {
                const dynamic_layout &l = self.layouts_[k];
                if (l.field_count > max_fields || l.storage > 1 ||
                    (l.kind != static_cast<std::uint32_t>(layout::aos) && l.kind != static_cast<std::uint32_t>(layout::soa) &&
                     l.kind != static_cast<std::uint32_t>(layout::aosoa))) {
                    v.fail();
                    return;
                }
                const auto name = name_view(l.name);
                if (v.failed || name.empty() || l.name.back() || !std::has_single_bit(l.align) || l.align > 64 ||
                    l.size % l.align || l.flags > 1 || (!l.size != !l.field_count) ||
                    (l.storage && (!l.size || l.flags || l.kind != static_cast<unsigned>(layout::aos))))
                    return v.fail();
                for (std::uint32_t i = 0; i < k; ++i)
                    if (name_view(self.layouts_[i].name) == name) return v.fail();
                std::uint64_t end = 0;
                for (std::uint32_t f = 0; f < l.field_count; ++f) {
                    if (l.type[f] > static_cast<unsigned>(field_kind::bytes) || self.names_[k].field[f].back())
                        return v.fail();
                    const auto width = field_kind_size(static_cast<field_kind>(l.type[f]));
                    // The same tiling define() requires: contiguous fields, no trailing padding.
                    if (!l.bytes[f] || l.offset[f] != end ||
                        (width && (width != l.bytes[f] || width > l.align || l.offset[f] % width)))
                        return v.fail();
                    end = std::uint64_t{l.offset[f]} + l.bytes[f];
                    if (end > l.size) return v.fail();
                }
                if (l.field_count && end != l.size) return v.fail();
                infos[self.base_ + k] = info_from(l);
            }
        }
    }

private:
    startup_array<dynamic_layout> layouts_;
    startup_array<dynamic_names> names_;
    std::uint32_t capacity_ = 0;
    std::uint32_t base_ = 0;
    std::uint32_t count_ = 0;
};
}

export namespace reisa {
template <class W> class dynamic_query;

// Runtime access to world W: w.dynamic() makes one (it is a pointer to the world).
template <class W> class dynamic_tier {
public:
    inline explicit dynamic_tier(W &w) noexcept : w_(&w) {}

    // A new runtime component: invalid_argument for a bad descriptor or a taken name,
    // capacity_exhausted after world_options::max_dynamic definitions.
    inline result<component_id> define(const component_desc &d) noexcept requires (!std::is_const_v<W>) {
        if (w_->iterating()) return std::unexpected(error::structural_change_during_iteration);
        const std::span<component_info> infos{w_->infos_.get(), w_->component_total()};
        // A runtime sparse_set gets its store first (at the id define() will assign), so a failed
        // reservation leaves no half-defined id.
        const std::uint32_t slot = w_->dynamic_.count();
        if (d.storage == backend_kind::sparse_set && slot < w_->dynamic_.capacity() && d.size != 0) {
            w_->dynamic_sparse_[slot] = byte_sparse_set::open(w_->pool_.capacity(), d.size, W::component_count + slot)??;
        }
        auto id = w_->dynamic_.define(d, infos, [&](std::string_view name) { return find(name).has_value(); });
        if (!id && slot < w_->dynamic_.capacity())
            w_->dynamic_sparse_[slot] = byte_sparse_set{};
        if (!id && w_->trace())
            w_->trace().on_trace({.kind = trace_kind::dynamic_rejected, .value = static_cast<std::uint64_t>(id.error())});
        return id;
    }

    // The id named `name`, static (the type's identifier) or runtime.
    inline std::optional<component_id> find(std::string_view name) const noexcept {
        for (std::uint32_t i = 0; i < W::component_count; ++i)
            if (std::string_view{W::component_names[i]} == name)
                return component_id{i};
        return w_->dynamic_.find(name);
    }
    inline std::string_view name(component_id id) const noexcept pre(defined(id)) {
        if (id.value < W::component_count)
            return W::component_names[id.value];
        return detail::name_view(w_->dynamic_.layout_of(id).name);
    }
    inline bool defined(component_id id) const noexcept { return w_->dynamic_.defined(id); }
    inline bool runtime(component_id id) const noexcept { return w_->dynamic_.runtime(id); }
    inline const component_info &info(component_id id) const noexcept pre(defined(id)) { return w_->infos_[id.value]; }
    inline field_kind kind_of(component_id id, std::uint32_t f) const noexcept pre(runtime(id)) {
        return static_cast<field_kind>(w_->dynamic_.layout_of(id).type[f]);
    }
    inline std::string_view field_name(component_id id, std::uint32_t f) const noexcept pre(runtime(id)) {
        return w_->dynamic_.field_name(id, f);
    }
    inline std::uint32_t count() const noexcept { return w_->dynamic_.count(); }

    // Adds runtime component `id` to e with `value` (info(id).size bytes; empty: zeroes).
    inline result<void> insert(entity e, component_id id, std::span<const std::byte> value = {}) noexcept requires (!std::is_const_v<W>) {
        if (w_->iterating()) return std::unexpected(error::structural_change_during_iteration);
        if (!runtime(id) || (!value.empty() && value.size() != info(id).size))
            return std::unexpected(error::invalid_argument);
        const auto *rec = w_->record(e);
        if (!rec)
            return std::unexpected(error::entity_dead);
        if (sparse(id))
            return store(id).insert(e, value);
        auto dst = w_->change_table(e,rec->at,id.value,true)??;
        scatter(dst.table,dst.row,id,value);
        if (info(id).track_changes) w_->stamp_added(dst,id.value);
        return {};
    }

    inline result<void> remove(entity e, component_id id) noexcept requires (!std::is_const_v<W>) {
        if (w_->iterating()) return std::unexpected(error::structural_change_during_iteration);
        if (!runtime(id))
            return std::unexpected(error::invalid_argument);
        const auto *rec = w_->record(e);
        if (!rec)
            return std::unexpected(error::entity_dead);
        if (sparse(id))
            return store(id).erase(e);
        w_->change_table(e,rec->at,id.value,false)??;
        return {};
    }

    // Whether e holds table component `id` (static or runtime).
    inline bool has(entity e, component_id id) const noexcept {
        const auto *rec = w_->record(e);
        if (!rec || !defined(id))
            return false;
        if (runtime(id) && sparse(id))
            return store(id).contains(e);
        return w_->tables_.mask(rec->at.table).test(id.value);
    }

    // fn(entity, std::span<std::byte> value) for every holder of runtime sparse_set component id.
    template <class Fn> inline void each_sparse(component_id id, Fn &&fn) requires (!std::is_const_v<W>) pre(runtime(id) && sparse(id)) {
        byte_sparse_set &s = store(id);
        w_->enter_iteration();
        for (std::uint32_t k = 0; k < s.count(); ++k)
            fn(s.handle(k), s.value(k));
        w_->leave_iteration();
    }
    inline bool sparse(component_id id) const noexcept { return info(id).storage == backend_kind::sparse_set; }

    // Copies e's runtime component into `out` (info(id).size bytes; bytes outside every field read
    // as zero in soa).
    inline result<void> read(entity e, component_id id, std::span<std::byte> out) const noexcept {
        if (runtime(id) && sparse(id)) {
            if (out.size() != info(id).size)
                return std::unexpected(error::invalid_argument);
            if (!w_->record(e))
                return std::unexpected(error::entity_dead);
            const std::byte *p = std::as_const(store(id)).find(e);
            if (!p)
                return std::unexpected(error::component_missing);
            std::memcpy(out.data(), p, out.size());
            return {};
        }
        auto at = where(e, id, out.size())??;
        const component_info &ci = info(id);
        if (ci.kind == layout::aos) {
            std::memcpy(out.data(), w_->tables_.field(at.table, at.row, id.value, 0) - ci.fields[0].offset, ci.size);
            return {};
        }
        std::ranges::fill(out, std::byte{0});
        for (std::uint32_t f = 0; f < ci.field_count; ++f)
            std::memcpy(out.data() + ci.fields[f].offset, w_->tables_.field(at.table, at.row, id.value, f), ci.fields[f].size);
        return {};
    }
    // Overwrites e's runtime component with `in` (info(id).size bytes).
    inline result<void> write(entity e, component_id id, std::span<const std::byte> in) noexcept requires (!std::is_const_v<W>) {
        if (runtime(id) && sparse(id)) {
            if (in.size() != info(id).size)
                return std::unexpected(error::invalid_argument);
            if (!w_->record(e))
                return std::unexpected(error::entity_dead);
            std::byte *p = store(id).find(e);
            if (!p)
                return std::unexpected(error::component_missing);
            std::memcpy(p, in.data(), in.size());
            return {};
        }
        auto at = where(e, id, in.size())??;
        scatter(at.table, at.row, id, in);
        stamp_changed(at.table, at.row, id);
        return {};
    }
    // Field f of e's runtime component, or nullptr if e lacks it.
    template <class T>
    inline T *field(entity e, component_id id, std::uint32_t f) noexcept requires (!std::is_const_v<W>)
        pre(runtime(id)) pre(f < info(id).field_count) pre(sizeof(T) == info(id).fields[f].size) {
        const auto *rec = w_->record(e);
        if (!rec)
            return nullptr;
        if (sparse(id)) {
            std::byte *p = store(id).find(e);
            return p ? reinterpret_cast<T *>(p + info(id).fields[f].offset) : nullptr;
        }
        if (!w_->tables_.mask(rec->at.table).test(id.value))
            return nullptr;
        if constexpr (!std::is_const_v<T>)
            stamp_changed(rec->at.table, rec->at.row, id); // a writable pointer counts as a write
        return reinterpret_cast<T *>(w_->tables_.field(rec->at.table, rec->at.row, id.value, f));
    }

    inline result<dynamic_query<W>> query(const dynamic_query_desc &d) noexcept requires (!std::is_const_v<W>) {
        const std::size_t data = d.write.size() + d.read.size();
        if (data > max_dynamic_terms || d.write.overflow || d.read.overflow || d.with.overflow || d.without.overflow ||
            d.changed.overflow || d.added.overflow)
            return std::unexpected(error::invalid_argument);
        query_cache_set::masks m;
        component_mask seen;
        dynamic_query<W> q(*w_);
        auto add = [&](component_id id, bool is_data, bool required) {
            if (!defined(id) || info(id).storage != backend_kind::table || seen.test(id.value) ||
                (is_data && info(id).empty))
                return false;
            seen.set(id.value);
            (required ? m.required : m.excluded).set(id.value);
            if (is_data)
                q.ids_[q.terms_++] = id.value;
            return true;
        };
        for (component_id id : d.write)
            if (!add(id, true, true))
                return std::unexpected(error::invalid_argument);
        q.write_mask_ = (1u << q.terms_) - 1;
        for (component_id id : d.read)
            if (!add(id, true, true))
                return std::unexpected(error::invalid_argument);
        for (component_id id : d.with)
            if (!add(id, false, true))
                return std::unexpected(error::invalid_argument);
        for (component_id id : d.without)
            if (!add(id, false, false))
                return std::unexpected(error::invalid_argument);
        // changed/added: a tracked table component, which the query also requires.
        auto add_change = [&](component_id id, bool added) {
            if (!defined(id) || info(id).storage != backend_kind::table || !info(id).track_changes)
                return false;
            if (!seen.test(id.value)) {
                seen.set(id.value);
                m.required.set(id.value);
            } else if (m.excluded.test(id.value)) {
                return false;
            }
            q.row_filters_ |= !added && info(id).track_rows;
            (added ? m.added : m.changed).set(id.value);
            q.changes_[q.change_count_++] = {id.value, added};
            return true;
        };
        for (component_id id : d.changed)
            if (!add_change(id, false))
                return std::unexpected(error::invalid_argument);
        for (component_id id : d.added)
            if (!add_change(id, true))
                return std::unexpected(error::invalid_argument);
        for (std::uint32_t k = 0; k < q.terms_; ++k)
            if ((q.write_mask_ >> k) & 1u)
                q.stamp_mask_ |= (w_->infos_[q.ids_[k]].track_changes ? 1u : 0u) << k;
        for (std::uint32_t k = 0; k < q.terms_; ++k)
            q.blocked_ |= w_->infos_[q.ids_[k]].kind == layout::aosoa;
        q.slot_ = w_->queries_.slot(m);
        if (q.slot_ == query_cache_set::none)
            return std::unexpected(error::capacity_exhausted);
        return q;
    }

private:
    inline byte_sparse_set &store(component_id id) const noexcept { return w_->dynamic_sparse_[id.value - w_->dynamic_.base()]; }
    inline void stamp_changed(std::uint32_t t, std::uint32_t row, component_id id) noexcept {
        if (info(id).track_changes)
            w_->tables_.stamp_changed(t, row >> w_->tables_.header(t).shift, id.value, w_->tick_);
    }

    inline result<location> where(entity e, component_id id, std::size_t bytes) const noexcept {
        if (!runtime(id) || bytes != info(id).size)
            return std::unexpected(error::invalid_argument);
        const auto *rec = w_->record(e);
        if (!rec)
            return std::unexpected(error::entity_dead);
        if (!w_->tables_.mask(rec->at.table).test(id.value))
            return std::unexpected(error::component_missing);
        return rec->at;
    }

    inline void scatter(std::uint32_t t, std::uint32_t row, component_id id, std::span<const std::byte> value) noexcept {
        const component_info &ci = info(id);
        if (ci.empty)
            return;
        table_store &tables = w_->tables_;
        if (ci.kind == layout::aos) {
            std::byte *dst = tables.field(t, row, id.value, 0) - ci.fields[0].offset;
            if (value.empty())
                std::memset(dst, 0, ci.size);
            else
                std::memcpy(dst, value.data(), ci.size);
            return;
        }
        for (std::uint32_t f = 0; f < ci.field_count; ++f) {
            std::byte *dst = tables.field(t, row, id.value, f);
            if (value.empty())
                std::memset(dst, 0, ci.fields[f].size);
            else
                std::memcpy(dst, value.data() + ci.fields[f].offset, ci.fields[f].size);
        }
    }

    W *w_;
};

// A compiled runtime query (dynamic_tier::query). Copyable; valid while its world lives.
template <class W> class dynamic_query {
public:
    template <class Fn> inline void each_chunk(Fn &&fn) {
        w_->enter_iteration();
        change_tick since = 0;
        if (change_count_ != 0) {
            since = w_->queries_.last_run(slot_);
        }
        table_store &tables = w_->tables_;
        for (std::uint32_t t : w_->queries_.refresh(slot_, tables)) {
            const table_header &h = tables.header(t);
            if (h.rows == 0)
                continue;
            dynamic_chunk c = chunk_template(t);
            for (std::uint32_t k = 0; k < terms_; ++k)
                c.offset_[k] = tables.offset(t, ids_[k]);
            for (std::uint32_t ch = 0; (ch << h.shift) < h.rows; ++ch) {
                bool pass = true;
                for (std::uint32_t k = 0; k < change_count_; ++k)
                    pass &= (changes_[k].added ? tables.added_tick(t, ch, changes_[k].id) : tables.changed_tick(t, ch, changes_[k].id)) > since;
                if (!pass)
                    continue;
                c.chunk_ = tables.chunk(t, ch);
                const std::uint32_t n = std::min(1u << h.shift, h.rows - (ch << h.shift));
                const entity *ents = tables.entities(t, ch);
                auto visit = [&](std::uint32_t first, std::uint32_t end) {
                    for (auto bits = stamp_mask_; bits; bits &= bits - 1) {
                        const auto id = ids_[std::countr_zero(bits)];
                        tables.stamp_changed(t, ch, id, w_->tick_);
                        if (tables.component(id).track_rows)
                            std::fill_n(tables.row_ticks(t, ch, id) + first, end - first, w_->tick_);
                    }
                    c.entities_ = ents + first;
                    c.first_ = first;
                    c.count_ = end - first;
                    fn(std::as_const(c));
                };
                auto matches = [&](std::uint32_t row) {
                    for (std::uint32_t k = 0; k < change_count_; ++k) {
                        const auto filter = changes_[k];
                        if (!filter.added && tables.component(filter.id).track_rows &&
                            tables.row_ticks(t, ch, filter.id)[row] <= since) return false;
                    }
                    return true;
                };
                const auto block = blocked_ ? aosoa_block : n;
                for (std::uint32_t f = 0; f < n; f += block) {
                    const auto end = std::min<std::uint32_t>(n, f + block);
                    if (!row_filters_) { visit(f, end); continue; }
                    auto at = f;
                    while (at < end) {
                        while (at < end && !matches(at)) ++at;
                        const auto start = at;
                        while (at < end && matches(at)) ++at;
                        if (start < at) visit(start, at);
                    }
                }
            }
        }
        if (change_count_) w_->queries_.last_run(slot_) = w_->tick_;
        w_->leave_iteration();
        if (change_count_) w_->finish_query();
    }

    inline std::uint32_t size() noexcept {
        std::uint32_t n = 0;
        for (std::uint32_t t : w_->queries_.refresh(slot_, w_->tables_))
            n += w_->tables_.header(t).rows;
        return n;
    }
    inline std::uint32_t terms() const noexcept { return terms_; }
    // The data-term index of `id`, or max_dynamic_terms when it is not a data term.
    inline std::uint32_t term(component_id id) const noexcept {
        for (std::uint32_t k = 0; k < terms_; ++k)
            if (ids_[k] == id.value)
                return k;
        return max_dynamic_terms;
    }

private:
    friend class dynamic_tier<W>;
    inline explicit dynamic_query(W &w) noexcept : w_(&w) {}

    inline dynamic_chunk chunk_template(std::uint32_t t) const noexcept {
        dynamic_chunk c;
        c.rows_ = 1u << w_->tables_.header(t).shift;
        c.terms_ = terms_;
        c.write_mask_ = write_mask_;
        for (std::uint32_t k = 0; k < terms_; ++k)
            c.info_[k] = &w_->tables_.component(ids_[k]);
        return c;
    }

    struct change_term {
        std::uint32_t id = 0;
        bool added = false;
    };
    W *w_;
    std::uint32_t slot_ = query_cache_set::none;
    std::uint32_t terms_ = 0;
    std::uint32_t write_mask_ = 0;
    std::uint32_t stamp_mask_ = 0; // writable terms with track_changes
    std::uint32_t change_count_ = 0;
    bool row_filters_ = false;
    bool blocked_ = false; // an aosoa term: one call per 16-row block
    std::array<std::uint32_t, max_dynamic_terms> ids_{};
    std::array<change_term, 2 * max_dynamic_terms> changes_{};
};
}
