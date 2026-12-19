export module reisa:world;
import hoshino;
import std;
import :core;
import :meta;
import :entities;
import :table;
import :storage;
import :sparse_set;
import :paged;
import :tag;
import :singleton;
import :query;
import :change;
import :events;
import :relation;
import :dynamic;
import :trace;

export namespace reisa {
// A world's component list, plus optional configuration elements (layout_default<L>, systems<...>).
template <class... Ts> struct schema {};

template <std::meta::info... Fns> struct systems {};

template <std::uint32_t N> struct capacity {
    static_assert(N > 0, "reisa: capacity<N> needs N > 0");
};
// count_stats: w.backend_stats<T>() counts moves and probes. Off by default: the
// counters and every increment are compiled out, so the hot path is unchanged.
struct count_stats {};
template <class... Ts> struct archetype {};
template <class... Ts> struct group {
    static_assert(sizeof...(Ts) >= 2, "reisa: group<Ts...> needs at least two components");
};

enum class page_size : std::uint8_t { standard, large };

struct world_options {
    std::uint32_t capacity = 0; // entities; 0: the schema's capacity<N>, else 1 << 20
    std::uint32_t max_tables = 1024;
    std::uint32_t chunk_bytes = 16u * 1024u;
    std::uint32_t max_queries = 256; // distinct query mask pairs with a cached match list
    std::uint32_t max_dynamic = 32;  // runtime component ids reserved after the static ones (:dynamic)
    trace_ref trace{};               // where the world reports notable events (:trace); null: nowhere
    page_size pages = page_size::large;
};

struct world_stats {
    std::uint32_t entities;
    std::uint32_t entity_capacity;
    std::uint32_t tables;
    std::uint32_t table_limit;
    std::uint64_t table_rows;
    std::uint64_t chunks;
    std::uint64_t table_bytes; // committed
    std::uint64_t large_page_bytes; // of table_bytes, backed by large pages
    std::uint32_t queries;
    std::uint32_t query_limit;
    std::uint32_t runtime_components;
    std::uint32_t runtime_limit;
    std::uint64_t tick;
};

namespace detail {
// Deferred component payloads are eight-byte aligned. Tags carry no bytes.
constexpr std::uint32_t command_aligned(std::uint32_t bytes) noexcept { return (bytes + 7u) & ~7u; }
template <class T> consteval std::uint32_t command_bytes() {
    static_assert(sizeof(T) <= std::numeric_limits<std::uint32_t>::max() - 7);
    return std::is_empty_v<T> ? 0u : static_cast<std::uint32_t>(sizeof(T));
}
template <class T> inline constexpr auto command_stride = command_aligned(command_bytes<T>());

consteval bool is_layout_default(std::meta::info t) {
    return std::meta::has_template_arguments(t) && std::meta::template_of(t) == ^^layout_default;
}
consteval bool is_systems(std::meta::info t) {
    return std::meta::has_template_arguments(t) && std::meta::template_of(t) == ^^systems;
}
consteval bool is_capacity(std::meta::info t) {
    return std::meta::has_template_arguments(t) && std::meta::template_of(t) == ^^capacity;
}
consteval bool is_archetype(std::meta::info t) {
    return std::meta::has_template_arguments(t) && std::meta::template_of(t) == ^^archetype;
}
consteval std::uint32_t schema_capacity(std::meta::info schema_type) {
    std::uint32_t n = 0;
    for (std::meta::info a : std::meta::template_arguments_of(schema_type))
        if (is_capacity(a)) {
            if (n != 0)
                reject("reisa: a schema takes at most one capacity<N>", a);
            n = std::meta::extract<std::uint32_t>(std::meta::template_arguments_of(a)[0]);
        }
    return n != 0 ? n : 1u << 20;
}
consteval bool declares_capacity(std::meta::info schema_type) {
    for (std::meta::info a : std::meta::template_arguments_of(schema_type))
        if (is_capacity(a))
            return true;
    return false;
}
consteval bool is_group(std::meta::info t) {
    return std::meta::has_template_arguments(t) && std::meta::template_of(t) == ^^group;
}
consteval std::vector<std::meta::info> groups_of(std::meta::info schema_type) {
    std::vector<std::meta::info> out;
    for (std::meta::info a : std::meta::template_arguments_of(schema_type))
        if (is_group(a))
            out.push_back(a);
    return out;
}
// The group (index into groups_of) that owns component t, or ~0u.
consteval std::uint32_t group_of(std::meta::info schema_type, std::meta::info t) {
    std::uint32_t k = 0, found = ~0u;
    for (std::meta::info g : groups_of(schema_type)) {
        for (std::meta::info m : std::meta::template_arguments_of(g))
            if (std::meta::dealias(m) == std::meta::dealias(t)) {
                if (found != ~0u)
                    reject("reisa: a component belongs to at most one group<Ts...>", t);
                found = k;
            }
        ++k;
    }
    return found;
}
consteval std::vector<std::meta::info> archetypes_of(std::meta::info schema_type) {
    std::vector<std::meta::info> out;
    for (std::meta::info a : std::meta::template_arguments_of(schema_type))
        if (is_archetype(a))
            out.push_back(a);
    return out;
}
consteval std::vector<std::meta::info> components_of(std::meta::info schema_type) {
    std::vector<std::meta::info> out;
    for (std::meta::info a : std::meta::template_arguments_of(schema_type))
        if (!is_layout_default(a) && !is_systems(a) && !is_capacity(a) && !is_archetype(a) && !is_group(a) &&
            a != ^^count_stats)
            out.push_back(a);
    return out;
}

// Stands in for the world when the schema reads a template system's signature: it is never
// completed, and only the declaration is substituted.
struct schema_probe {};

// What the listed systems' signatures say about component t. Computed per component (nothing
// reflection-valued is stored in the world, so its module interface stays plain data).
consteval void add_hint(inference_hints &h, std::meta::info t, std::meta::info term) {
    using namespace std::meta;
    if (!has_template_arguments(term))
        return;
    const info tmpl = template_of(term);
    const info arg = dealias(template_arguments_of(term)[0]);
    if (tmpl == ^^optional)
        add_hint(h, t, arg);
    else if (tmpl == ^^up)
        h.referenced |= arg == t || dealias(template_arguments_of(term)[1]) == t;
    else if (tmpl == ^^with || tmpl == ^^without)
        h.filtered |= arg == t;
    else if (tmpl == ^^read || tmpl == ^^write || tmpl == ^^changed || tmpl == ^^added)
        h.referenced |= arg == t;
}
consteval inference_hints hints_for(std::meta::info schema_type, std::meta::info t) {
    using namespace std::meta;
    inference_hints out;
    t = dealias(t);
    for (info a : template_arguments_of(schema_type)) {
        if (!is_systems(a))
            continue;
        out.listed = true;
        for (info arg : template_arguments_of(a)) {
            const info fn = extract<info>(arg);
            if (!is_function_template(fn))
                reject("reisa: schema systems<...> lists template systems (template <class W> void f(reisa::query<W, ...>)); "
                       "a plain system gets schedule::advice instead",
                       fn);
            for (info p : parameters_of(substitute(fn, {^^schema_probe}))) {
                const info pt = dealias(remove_cvref(type_of(p)));
                if (pt == ^^schema_probe) {
                    out.exclusive = true; // takes the whole world
                } else if (has_template_arguments(pt) && template_of(pt) == ^^query) {
                    const auto args = template_arguments_of(pt);
                    for (std::size_t k = 1; k < args.size(); ++k)
                        add_hint(out, t, args[k]);
                } else if (!has_template_arguments(pt)) {
                    out.referenced |= pt == t; // a resource parameter
                }
                // command_buffer<W>& and executor& name no component
            }
        }
    }
    return out;
}
consteval layout layout_of_schema(std::meta::info schema_type) {
    layout l = default_layout;
    for (std::meta::info a : std::meta::template_arguments_of(schema_type))
        if (is_layout_default(a))
            l = std::meta::extract<layout>(std::meta::template_arguments_of(a)[0]);
    return l;
}
template <class T, class Schema>
inline constexpr component_info schema_info_v = [] {
    constexpr inference_hints h = hints_for(^^Schema, ^^T);
    if constexpr (!h.listed)
        return component_info_v<T, layout_of_schema(^^Schema)>;
    else
        return describe_component(^^T, layout_of_schema(^^Schema), h);
}();

// Where a live entity is, with its full handle: one 16-byte read answers both "is e alive?" and
// "where is it?" (a stale handle never equals the stored one). Four records share a cache line.
struct entity_record {
    entity handle;
    location at;
};
static_assert(sizeof(entity_record) == 16);

// The placeholder in the store tuple for components that live in tables.
struct in_table {};

// The store type of component t under info ci.
consteval std::meta::info store_of(std::meta::info t, const component_info &ci) {
    return match (ci.storage) -> std::meta::info {
        case backend_kind::table => ^^in_table;
        case backend_kind::sparse_set => std::meta::substitute(^^sparse_set_store, {t});
        case backend_kind::paged => std::meta::substitute(^^paged_store, {t});
        case backend_kind::tag => std::meta::substitute(^^tag_store, {t});
        case backend_kind::singleton => std::meta::substitute(^^singleton_store, {t});
        case backend_kind::event => std::meta::substitute(^^event_stream, {t});
        case backend_kind::relation => ci.relation_exclusive ? ^^relation_store : ^^pair_store;
        case backend_kind::user => std::meta::substitute(user_backend_of(t), {t});
    };
}
consteval bool entity_keyed(backend_kind k) {
    return k == backend_kind::sparse_set || k == backend_kind::paged || k == backend_kind::tag || k == backend_kind::user;
}

}

template <class Schema> class world {
    template <class, class...> friend class query;
    template <class> friend class dynamic_tier;
    template <class> friend class dynamic_query;

public:
    static constexpr layout schema_layout = detail::layout_of_schema(^^Schema);
    static constexpr auto component_types = std::define_static_array(detail::components_of(^^Schema));
    static constexpr std::uint32_t component_count = static_cast<std::uint32_t>(component_types.size());
    static_assert(component_count <= max_components, "reisa: component count exceeds configured mask capacity");

    // The id of component T in this world; a compile error names a type outside the schema.
    template <class T> static consteval std::uint32_t id_of() {
        for (std::uint32_t i = 0; i < component_count; ++i)
            if (component_types[i] == ^^T)
                return i;
        detail::reject("reisa: the component is not in this world's schema", ^^T);
    }
    // With the listed systems' hints (schema element systems<...>).
    template <class T>
    static constexpr component_info info_of = detail::schema_info_v<T, Schema>;
    // explain_layout<T>() as this world decided it (with the schema's systems).
    template <class T> static consteval std::string_view explain() { return detail::explain_text(^^T, info_of<T>); }
    // The id of static component T, for the runtime tier (:dynamic) and query.with_id.
    template <class T> static constexpr component_id id = {id_of<T>()};
    // Each static component's qualified name, for dynamic_tier::find.
    static constexpr std::array<const char *, component_count> component_names = [] {
        std::array<const char *, component_count> a{};
        template for (constexpr std::size_t i : std::views::iota(std::size_t{0}, std::size_t{component_count}))
            a[i] = std::define_static_string(std::meta::display_string_of(std::meta::dealias(component_types[i])));
        for (std::size_t i = 0; i < a.size(); ++i)
            for (std::size_t j = 0; j < i; ++j)
                if (std::string_view{a[i]} == a[j]) throw "reisa: duplicate reflected component name";
        return a;
    }();

    static constexpr std::array<component_info, component_count> infos = [] {
        std::array<component_info, component_count> a{};
        template for (constexpr std::size_t i : std::views::iota(std::size_t{0}, std::size_t{component_count}))
            a[i] = info_of<typename[:component_types[i]:]>;
        return a;
    }();

    // The store of each component, in schema order (in_table for table components).
    template <class T> using store_t = [:detail::store_of(^^T, info_of<T>):];
    using stores_type = [:std::meta::substitute(^^std::tuple, [] {
        std::vector<std::meta::info> v;
        for (std::size_t i = 0; i < component_count; ++i)
            v.push_back(detail::store_of(component_types[i], infos[i]));
        return v;
    }()):];

    template <class T> static constexpr bool in_table = info_of<T>.storage == backend_kind::table;
    template <class T> static constexpr bool keyed = detail::entity_keyed(info_of<T>.storage);
    template <class T> static constexpr bool tracked = info_of<T>.removal_capacity != 0;
    template <class T> static constexpr bool entity_component = keyed<T> || in_table<T>;
    template <class T> static constexpr bool is_relation = info_of<T>.storage == backend_kind::relation;
    // An exclusive relation (one parent per source, a hierarchy) or a set of pairs.
    template <class T> static constexpr bool is_hierarchy = is_relation<T> && info_of<T>.relation_exclusive;
    template <class T> static constexpr bool is_pair_relation = is_relation<T> && !info_of<T>.relation_exclusive;

    world() = default;
    world(world &&) noexcept = default;
    world &operator=(world &&) noexcept = default;

    static constexpr std::uint32_t default_capacity = detail::schema_capacity(^^Schema);
    // Whether the schema names capacity<N> (reisa.sunna sizes its image from it).
    static constexpr bool declared_capacity = detail::declares_capacity(^^Schema);
    static constexpr bool counting_stats = [] {
        for (std::meta::info a : std::meta::template_arguments_of(^^Schema))
            if (a == ^^count_stats)
                return true;
        return false;
    }();
    template <class T> static constexpr bool replicated = info_of<T>.replicated;

    inline static result<world> open(world_options options = {}) noexcept {
        if (options.capacity == 0)
            options.capacity = default_capacity;
        world w;
        w.trace_ = options.trace;
        if (options.pages == page_size::large && hoshino::memory::large_page_size() == 0)
            if (w.trace_)
                w.trace_.on_trace({trace_kind::large_pages_unavailable});
        if (component_count + std::uint64_t{options.max_dynamic} > max_components)
            return std::unexpected(error::invalid_argument);
        const std::uint32_t total = component_count + options.max_dynamic;
        if constexpr (declared_capacity || std::ranges::any_of(infos, [](const auto &info) { return info.replicated; }))
            w.import_masks_ = make_array<component_mask>(options.max_tables)??;
        w.infos_ = make_array<component_info>(std::max(1u, total))??;
        std::ranges::copy(infos, w.infos_.get());
        w.dynamic_ = detail::dynamic_registry::open(options.max_dynamic, component_count)??;
        w.dynamic_sparse_ = make_array<byte_sparse_set>(std::max(1u, options.max_dynamic))??;
        w.pool_ = entity_pool::open({.capacity = options.capacity})??;
        w.tables_ = table_store::open(std::span<const component_info>{w.infos_.get(), total}, {.capacity = options.capacity, .max_tables = options.max_tables,
                                               .chunk_bytes = options.chunk_bytes,
                                               .large_granule = options.pages == page_size::large ? hoshino::memory::large_page_size() : 0})??;
        w.where_ = slab<detail::entity_record>::open(options.capacity, 3)??;
        w.queries_ = query_cache_set::open(options.max_queries, options.max_tables)??;
        // `??` inside the expansion returns from open() at the first store that fails.
        template for (constexpr std::size_t i : std::views::iota(std::size_t{0}, std::size_t{component_count})) {
            using T = [:component_types[i]:];
            if constexpr (keyed<T>) {
                static_assert(storage_backend<store_t<T>>, "reisa: the component's backend does not satisfy reisa::storage_backend");
                if constexpr (info_of<T>.storage == backend_kind::sparse_set)
                    std::get<i>(w.stores_) = store_t<T>::open(options.capacity, i)??;
                else
                    std::get<i>(w.stores_) = store_t<T>::open(options.capacity)??;
            } else if constexpr (info_of<T>.storage == backend_kind::relation) {
                constexpr std::uint32_t edges = info_of<T>.relation_edges;
                if constexpr (info_of<T>.relation_exclusive)
                    std::get<i>(w.stores_) = relation_store::open(options.capacity, info_of<T>.relation_depth)??;
                else
                    std::get<i>(w.stores_) = pair_store::open(options.capacity,
                        edges != 0 ? edges : static_cast<std::uint32_t>(std::min<std::uint64_t>(
                                                 std::uint64_t{options.capacity} * 4, 1u << 30)))??;
            } else if constexpr (info_of<T>.storage == backend_kind::event) {
                std::get<i>(w.stores_) = event_stream<T>::open(info_of<T>.event_capacity, options.capacity)??;
            }
            if constexpr (tracked<T>)
                w.removals_[i] = removal_log::open(info_of<T>.removal_capacity)??;
        }
        w.build_archetypes()??;
        return w;
    }

    inline std::uint32_t size() const noexcept { return pool_.size(); }
    inline std::uint32_t capacity() const noexcept { return pool_.capacity(); }
    inline entity at(std::uint32_t index) const noexcept { return pool_.at(index); }

    // The entity pool as a replication image (reisa.sunna): entity_pool::export_image.
    inline void export_entities(std::span<std::uint32_t> slots, std::span<std::uint32_t> free,
                                std::span<std::uint32_t, 4> meta) const noexcept {
        pool_.export_image(slots, free, meta);
    }
    // A fully live image needs no structural edits if every generation
    // matches and every occupied table already has the transmitted columns.
    inline bool matches_dense_replica(std::span<const std::uint32_t> slots, component_mask columns) const noexcept {
        if (pool_.extent() != slots.size() || pool_.size() != slots.size()) return false;
        std::uint32_t different = 0;
        for (std::uint32_t i = 0; i < slots.size(); ++i) different |= pool_.slot_word(i) ^ slots[i];
        if (different) return false;
        for (std::uint32_t t = 0; t < tables_.table_count(); ++t)
            if (tables_.header(t).rows && !tables_.mask(t).covers(columns)) return false;
        return true;
    }

    // Count intermediate archetypes in exactly the order in which the bridge
    // adds/removes components. Survivors keep all of their local columns.
    template<class Enumerate>
    result<void> check_import_tables(std::span<const std::uint32_t> slots, Enumerate enumerate) noexcept {
        if (!import_masks_) return std::unexpected(error::invalid_argument);
        const auto available = tables_.options().max_tables - tables_.table_count();
        std::uint32_t needed = 0;
        for (std::uint32_t i = 0; i < slots.size(); ++i) {
            if (slots[i] <= entity::max_generation) continue;
            const auto e = pool_.at(i);
            component_mask mask{};
            if (!e.is_null() && entity_pool::word_of(e) == slots[i])
                mask = tables_.mask(where_[i].at.table);
            bool fits = true;
            enumerate(i, [&](std::uint32_t id, bool present) {
                if (!fits || mask.test(id) == present) return;
                if (present) mask.set(id);
                else mask.reset(id);
                if (tables_.known(mask)) return;
                for (std::uint32_t j = 0; j < needed; ++j) if (mask == import_masks_[j]) return;
                if (needed == available) fits = false;
                else import_masks_[needed++] = mask;
            });
            if (!fits) return std::unexpected(error::capacity_exhausted);
        }
        return {};
    }

    inline result<void> import_entities(std::span<const std::uint32_t> slots, std::span<const std::uint32_t> free,
                                        std::span<const std::uint32_t, 4> meta) noexcept {
        if (iterating()) return std::unexpected(error::structural_change_during_iteration);
        if (meta[0] > slots.size() || meta[0] > pool_.capacity())
            return std::unexpected(error::invalid_argument);
        for (std::uint32_t i = 0; i < pool_.extent(); ++i) {
            const entity e = pool_.at(i);
            if (!e.is_null() && (i >= meta[0] || slots[i] != entity_pool::word_of(e)))
                destroy(e)??;
        }
        pool_.assign_image(slots, free, meta)??;
        for (std::uint32_t i = 0; i < meta[0]; ++i) {
            const entity e = pool_.at(i);
            if (e.is_null() || (i < where_extent_ && where_[i].handle == e))
                continue;
            if (i >= where_extent_)
                extend_records(i)??;
            where_[i] = {e, {0, tables_.append(0, e)??}};
        }
        return {};
    }

    inline dynamic_tier<world> dynamic() noexcept { return dynamic_tier<world>(*this); }
    inline dynamic_tier<const world> dynamic() const noexcept { return dynamic_tier<const world>(*this); }
    // Static components plus the runtime reserve.
    inline std::uint32_t component_total() const noexcept { return tables_.component_total(); }
    inline bool alive(entity e) const noexcept { return record(e) != nullptr; }

    inline bool iterating() const noexcept {
        return std::atomic_ref<const std::uint32_t>(iterating_).load(std::memory_order_relaxed) != 0;
    }
    inline const table_store &tables() const noexcept { return tables_; }

    inline result<entity> create() noexcept { return spawn(); }

    template <class... Cs> [[=hoshino::hot]] inline result<entity> spawn(const Cs &...cs) noexcept {
        if (iterating()) return std::unexpected(error::structural_change_during_iteration);
        static_assert((entity_component<Cs> && ...),
                      "reisa: resources and events are not entity-keyed; use world::resource<T>() or world::events<T>()");
        static constexpr component_mask mask = [] {
            component_mask m;
            ((in_table<Cs> ? m.set(id_of<Cs>()) : void()), ...);
            return m;
        }();
        static constexpr std::uint32_t slot = [] {
            std::uint64_t h = 0x9E3779B97F4A7C15ULL;
            for (std::uint64_t w : mask.words)
                h = hoshino::splitmix64_mix(h ^ w);
            return static_cast<std::uint32_t>(h >> 58); // 0..63
        }();
        return spawn_row(cached_table(mask, slot), [&](auto put) noexcept { (put(cs), ...); });
    }

    inline result<entity> spawn_packed(const component_mask &which, const std::byte *payload) noexcept {
        if (iterating()) return std::unexpected(error::structural_change_during_iteration);
        static constexpr component_mask table_components = [] {
            component_mask m;
            template for (constexpr std::size_t i :
                          std::views::iota(std::size_t{0}, std::size_t{component_count})) {
                using T = [:component_types[i]:];
                if constexpr (in_table<T>)
                    m.set(static_cast<std::uint32_t>(i));
            }
            return m;
        }();
        return spawn_row(tables_.find_or_create(which & table_components), [&](auto put) noexcept {
            template for (constexpr auto type : component_types) {
                using T = [:type:];
                if constexpr (entity_component<T>) {
                    if (which.test(id_of<T>())) {
                        T value{};
                        if constexpr (!std::is_empty_v<T>) {
                            std::memcpy(&value, payload, sizeof(T));
                            payload += detail::command_stride<T>;
                        }
                        put(value);
                    }
                }
            }
        });
    }

    // spawn's placement: a new handle and its row at the end of table t, recorded in where_.
    inline result<entity> new_row(std::uint32_t t) noexcept {
        auto e = pool_.create();
        if (!e) {
            report(e.error(), trace_kind::entity_limit, pool_.capacity());
            return e;
        }
        if (const std::uint32_t i = e->index(); i >= where_extent_) [[unlikely]] {
            if (i == where_extent_ && i < where_.committed()) {
                ++where_extent_; // the next record, already committed (slots reused in order)
            } else if (auto r = extend_records(i); !r) {
                (void)pool_.destroy(*e);
                return std::unexpected(r.error());
            }
        }
        auto row = tables_.append(t, *e);
        if (!row) {
            (void)pool_.destroy(*e);
            return std::unexpected(row.error());
        }
        where_[e->index()] = {*e, {t, *row}};
        return e;
    }

    [[=hoshino::hot]] [[gnu::always_inline]] inline result<void> destroy(entity e) noexcept {
        if (iterating()) return std::unexpected(error::structural_change_during_iteration);
        const detail::entity_record *rec = record(e);
        if (!rec)
            return std::unexpected(error::entity_dead);
        const location at = rec->at;
        template for (constexpr std::size_t i : std::views::iota(std::size_t{0}, std::size_t{component_count})) {
            using T = [:component_types[i]:];
            if constexpr (keyed<T>) {
                auto &s = std::get<i>(stores_);
                if (s.contains(e)) {
                    group_leave<T>(e);
                    (void)s.erase(e);
                    if constexpr (tracked<T>)
                        removals_[i].record(e);
                }
            } else if constexpr (in_table<T> && tracked<T>) {
                if (tables_.mask(at.table).test(i))
                    removals_[i].record(e);
            } else if constexpr (is_relation<T>) {
                std::get<i>(stores_).erase(e); // children become roots (:relation)
            }
        }
        if (dynamic_.count() != 0) [[unlikely]]
            erase_runtime_sparse(e);
        relocate(tables_.erase(at.table, at.row), at);
        where_[e.index()].handle = entity::null();
        return pool_.destroy(e);
    }

    template <class T> inline bool has(entity e) const noexcept {
        count_probe<T>();
        const detail::entity_record *rec = record(e);
        if (!rec)
            return false;
        if constexpr (in_table<T>)
            return tables_.mask(rec->at.table).test(id_of<T>());
        else
            return store<T>().contains(e);
    }

    // Adds T to e; already_present if e has it (use set to overwrite).
    template <class T> [[=hoshino::hot]] inline result<void> insert(entity e, const T &value) noexcept {
        if (iterating()) return std::unexpected(error::structural_change_during_iteration);
        count_move<T>();
        static_assert(entity_component<T>, "reisa: resources and events are not entity-keyed");
        const detail::entity_record *rec = record(e);
        if (!rec)
            return std::unexpected(error::entity_dead);
        if constexpr (!in_table<T>) {
            return insert_backend(e, value);
        } else {
            constexpr std::uint32_t c = id_of<T>();
            auto dst = change_table(e, rec->at, c, true)??;
            write_component<T, true>(dst.table, dst.row, value);
            if constexpr (info_of<T>.track_changes)
                stamp_added(dst,c);
            return {};
        }
    }

    template <class T> [[=hoshino::hot]] inline result<void> remove(entity e) noexcept {
        if (iterating()) return std::unexpected(error::structural_change_during_iteration);
        count_move<T>();
        static_assert(entity_component<T>, "reisa: resources and events are not entity-keyed");
        const detail::entity_record *rec = record(e);
        if (!rec)
            return std::unexpected(error::entity_dead);
        if constexpr (!in_table<T>) {
            if (store<T>().contains(e))
                group_leave<T>(e);
            auto r = store<T>().erase(e);
            if constexpr (tracked<T>)
                if (r)
                    removals_[id_of<T>()].record(e);
            return r;
        } else {
            constexpr std::uint32_t c = id_of<T>();
            change_table(e, rec->at, c, false)??;
            if constexpr (tracked<T>)
                removals_[c].record(e);
            return {};
        }
    }

    template <class T> [[=hoshino::hot]] inline result<T> get(entity e) const noexcept {
        count_probe<T>();
        const detail::entity_record *rec = record(e);
        if (!rec)
            return std::unexpected(error::entity_dead);
        if constexpr (!in_table<T>) {
            const T *p = store<T>().find(e);
            if (!p)
                return std::unexpected(error::component_missing);
            return *p;
        } else {
            const location at = rec->at;
            if (!tables_.mask(at.table).test(id_of<T>()))
                return std::unexpected(error::component_missing);
            return read_component<T>(at.table, at.row);
        }
    }

    template <class T> [[=hoshino::hot]] inline result<void> set(entity e, const T &value) noexcept {
        count_probe<T>();
        const detail::entity_record *rec = record(e);
        if (!rec)
            return std::unexpected(error::entity_dead);
        if constexpr (!in_table<T>) {
            T *p = store<T>().find_mut(e);
            if (!p)
                return std::unexpected(error::component_missing);
            *p = value;
            return {};
        } else {
            const location at = rec->at;
            if (!tables_.mask(at.table).test(id_of<T>()))
                return std::unexpected(error::component_missing);
            write_component(at.table, at.row, value);
            return {};
        }
    }

    template <class T, class Fn> [[=hoshino::hot]] inline result<void> patch(entity e, Fn &&fn) noexcept {
        count_probe<T>();
        if constexpr (!in_table<T>) {
            if (!record(e))
                return std::unexpected(error::entity_dead);
            T *p = store<T>().find_mut(e);
            if (!p)
                return std::unexpected(error::component_missing);
            std::forward<Fn>(fn)(*p);
            return {};
        } else {
            const detail::entity_record *rec = record(e);
            if (!rec)
                return std::unexpected(error::entity_dead);
            const location at = rec->at;
            if (!tables_.mask(at.table).test(id_of<T>()))
                return std::unexpected(error::component_missing);
            const table_header &h = tables_.header(at.table);
            const std::uint32_t chunk = at.row >> h.shift;
            if constexpr (info_of<T>.track_changes)
                tables_.stamp_changed(at.table, chunk, id_of<T>(), tick_);
            if constexpr (info_of<T>.track_rows)
                tables_.stamp_row(at.table, at.row, id_of<T>(), tick_);
            if constexpr (info_of<T>.kind == layout::aos && !info_of<T>.empty) {
                // aos: the component is a whole struct in the chunk; modify it in place.
                T *p = reinterpret_cast<T *>(tables_.chunk(at.table, chunk) + tables_.offset(at.table, id_of<T>())) +
                       (at.row & ((1u << h.shift) - 1));
                std::forward<Fn>(fn)(*p);
            } else {
                T v = read_component<T>(at.table, at.row);
                std::forward<Fn>(fn)(v);
                write_component(at.table, at.row, v);
            }
            return {};
        }
    }

    template <class V> inline void visit_state(this auto &self, V &v) {
        self.pool_.visit_state(v);
        // Runtime descriptors first: the tables size their rows from them on restore.
        self.dynamic_.visit_state(v, std::span{self.infos_.get(), self.component_total()});
        if constexpr (V::restoring) {
            if (v.failed) return;
            for (auto name : component_names) if (self.dynamic_.find(name)) return v.fail();
        }
        self.tables_.visit_state(v, component_count + self.dynamic_.count());
        v.state(self.tick_);
        // The location records are derived from the tables' entity columns: not saved, rebuilt.
        if constexpr (V::restoring)
            if (v.failed || !self.tick_ || !self.rebuild_locations()) return v.fail();
        template for (constexpr std::size_t i : std::views::iota(std::size_t{0}, std::size_t{component_count})) {
            using T = [:component_types[i]:];
            if constexpr (!in_table<T>) {
                static_assert(requires { std::get<i>(self.stores_).visit_state(v); },
                              "reisa: snapshotting this world needs visit_state on every backend (see :snapshot)");
                auto &backend = std::get<i>(self.stores_);
                backend.visit_state(v);
                if constexpr (V::restoring) {
                    if (v.failed) return;
                    if constexpr (is_hierarchy<T>) {
                        for (const auto &link : backend.order())
                            if (!self.pool_.alive(link.self) || (!link.parent.is_null() && !self.pool_.alive(link.parent)))
                                return v.fail();
                    } else if constexpr (is_pair_relation<T>) {
                        for (const auto &edge : backend.edges())
                            if (!self.pool_.alive(edge.source) || !self.pool_.alive(edge.target)) return v.fail();
                    } else if constexpr (info_of<T>.storage == backend_kind::sparse_set ||
                                         info_of<T>.storage == backend_kind::paged ||
                                         info_of<T>.storage == backend_kind::tag) {
                        backend.for_each([&](entity e, const T &) {
                            if constexpr (info_of<T>.storage == backend_kind::tag) {
                                if (self.pool_.at(e.index()).is_null()) v.fail();
                            } else if (!self.pool_.alive(e)) v.fail();
                        });
                    }
                }
            }
            if constexpr (tracked<T>)
                self.removals_[i].visit_state(v);
        }
        self.queries_.visit_state(v, self.tick_);
        // Runtime sparse_set stores, after the registry restored which ids exist.
        for (std::uint32_t k = 0; k < self.dynamic_.capacity(); ++k) {
            const component_info &ci = self.infos_[self.dynamic_.base() + k];
            const bool sparse = k < self.dynamic_.count() && ci.storage == backend_kind::sparse_set;
            if constexpr (V::restoring) {
                if (!sparse) {
                    self.dynamic_sparse_[k] = byte_sparse_set{};
                    continue;
                }
                if (!self.dynamic_sparse_[k].is_open() || self.dynamic_sparse_[k].value_size() != ci.size) {
                    auto s = byte_sparse_set::open(self.pool_.capacity(), ci.size, component_count + k);
                    if (!s) {
                        v.fail();
                        return;
                    }
                    self.dynamic_sparse_[k] = std::move(*s);
                }
            }
            if (sparse) {
                self.dynamic_sparse_[k].visit_state(v);
                if constexpr (V::restoring) {
                    if (v.failed) return;
                    for (std::uint32_t j = 0; j < self.dynamic_sparse_[k].count(); ++j)
                        if (!self.pool_.alive(self.dynamic_sparse_[k].handle(j))) return v.fail();
                }
            }
        }
        // Group sizes are derived from the dense arrays (members are their common prefix).
        if constexpr (V::restoring)
            if (!v.failed) self.recount_groups();
    }

    template <class R> inline result<void> attach(entity child, entity parent) noexcept {
        if (iterating()) return std::unexpected(error::structural_change_during_iteration);
        static_assert(is_relation<R>, "reisa: attach<R> needs [[=reisa::relation{}]] on R");
        if (!record(child) || !record(parent))
            return std::unexpected(error::entity_dead);
        return store<R>().attach(child, parent);
    }
    template <class R> inline result<void> detach(entity child) noexcept {
        if (iterating()) return std::unexpected(error::structural_change_during_iteration);
        static_assert(is_hierarchy<R>, "reisa: detach<R>(e) needs an exclusive relation; pairs take detach<R>(source, target)");
        if (!record(child))
            return std::unexpected(error::entity_dead);
        return store<R>().detach(child);
    }
    // Removes the edge source -> target of a non-exclusive relation (component_missing if absent).
    template <class R> inline result<void> detach(entity source, entity target) noexcept {
        if (iterating()) return std::unexpected(error::structural_change_during_iteration);
        static_assert(is_pair_relation<R>, "reisa: detach<R>(source, target) needs relation{.exclusive = false}");
        if (!record(source) || !record(target))
            return std::unexpected(error::entity_dead);
        return store<R>().detach(source, target);
    }
    // Pairs: whether source -> target exists; the targets of a source and the sources of
    // a target, as spans valid until the next change to R.
    template <class R> inline bool related(entity source, entity target) const noexcept {
        static_assert(is_pair_relation<R>, "reisa: related<R> needs relation{.exclusive = false}");
        return record(source) && record(target) && store<R>().related(source, target);
    }
    template <class R> inline std::span<const entity> targets(entity source) noexcept {
        static_assert(is_pair_relation<R>, "reisa: targets<R> needs relation{.exclusive = false}");
        return record(source) ? store<R>().targets(source) : std::span<const entity>{};
    }
    template <class R> inline std::span<const entity> sources(entity target) noexcept {
        static_assert(is_pair_relation<R>, "reisa: sources<R> needs relation{.exclusive = false}");
        return record(target) ? store<R>().sources(target) : std::span<const entity>{};
    }
    template <class R> inline const pair_store &pairs() const noexcept {
        static_assert(is_pair_relation<R>, "reisa: pairs<R> needs relation{.exclusive = false}");
        return store<R>();
    }

    template <class R> inline entity parent(entity e) const noexcept {
        static_assert(is_hierarchy<R>, "reisa: parent<R> needs an exclusive [[=reisa::relation{}]] on R");
        return record(e) ? store<R>().parent(e) : entity::null();
    }
    template <class R> inline const relation_store &relation() const noexcept {
        static_assert(is_hierarchy<R>, "reisa: relation<R> needs an exclusive [[=reisa::relation{}]] on R");
        return store<R>();
    }

    // Visits every member of R parents first: fn(child, parent), parent null for roots.
    template <class R, class Fn> inline void cascade(Fn &&fn) {
        static_assert(is_hierarchy<R>, "reisa: cascade<R> needs an exclusive [[=reisa::relation{}]] on R");
        const relation_store &rs = store<R>();
        enter_iteration();
        for (const relation_link &l : rs.order())
            fn(l.self, l.parent);
        leave_iteration();
    }

    template <class R, class T, class Fn> inline void cascade(Fn &&fn) {
        static_assert(is_hierarchy<R>, "reisa: cascade<R, T> needs an exclusive [[=reisa::relation{}]] on R");
        static_assert(entity_component<T> && !info_of<T>.empty, "reisa: cascade<R, T> needs an entity-keyed data component");
        const relation_store &rs = store<R>();
        enter_iteration();
        if constexpr (in_table<T> && info_of<T>.kind == layout::aos) {
            aos_cursor<T, true> self_at{this};
            aos_cursor<T, false> up_at{this};
            const detail::entity_record *where = where_.data();
            for (const relation_link &l : rs.order()) {
                T *self = self_at.address(where[l.self.index()].at);
                if (!self)
                    continue;
                const T *up = l.parent.is_null() ? nullptr : up_at.address(where[l.parent.index()].at);
                fn(*self, up);
            }
        } else {
            for (const relation_link &l : rs.order()) {
                const entity e = l.self, p = l.parent;
                if constexpr (in_table<T>) {
                    const location at = where_.data()[e.index()].at;
                    if (!tables_.mask(at.table).test(id_of<T>()))
                        continue;
                    T self = read_component<T>(at.table, at.row);
                    T up{};
                    bool has_up = false;
                    if (!p.is_null()) {
                        const location pa = where_.data()[p.index()].at;
                        if ((has_up = tables_.mask(pa.table).test(id_of<T>())))
                            up = read_component<T>(pa.table, pa.row);
                    }
                    fn(self, has_up ? &up : nullptr);
                    write_component(at.table, at.row, self);
                } else {
                    T *self = store<T>().find_mut(e);
                    if (!self)
                        continue;
                    fn(*self, p.is_null() ? nullptr : store<T>().find(p));
                }
            }
        }
        leave_iteration();
    }

    // The event stream of an event component ([[=reisa::event{N}]]).
    template <class T> inline event_stream<T> &events() noexcept {
        static_assert(info_of<T>.storage == backend_kind::event, "reisa: events<T> needs [[=reisa::event{N}]]");
        return std::get<id_of<T>()>(stores_);
    }
    template <class T> inline const event_stream<T> &events() const noexcept {
        static_assert(info_of<T>.storage == backend_kind::event, "reisa: events<T> needs [[=reisa::event{N}]]");
        return std::get<id_of<T>()>(stores_);
    }

    // Entities whose T was removed or destroyed since the last advance() ([[=reisa::track_removals{N}]]).
    template <class T> inline std::span<const entity> removed() const noexcept {
        static_assert(tracked<T>, "reisa: removed<T> needs [[=reisa::track_removals{N}]]");
        return removals_[id_of<T>()].entries();
    }
    template <class T> inline std::uint32_t removed_overflow() const noexcept {
        static_assert(tracked<T>, "reisa: removed<T> needs [[=reisa::track_removals{N}]]");
        return removals_[id_of<T>()].overflow();
    }

    inline change_tick tick() const noexcept { return tick_; }
    // The scheduler brackets a wave on its calling thread, outside worker execution.
    inline void begin_wave() noexcept pre(!in_wave_ && !iterating()) { in_wave_ = true; }
    inline void end_wave() noexcept pre(in_wave_ && !iterating()) {
        in_wave_ = false;
        if (std::exchange(wave_change_, false)) finish_query();
    }

    // Advance generations so pre-reset handles cannot name new entities.
    inline result<void> clear() noexcept {
        if (iterating()) return std::unexpected(error::structural_change_during_iteration);
        pool_.clear();
        tables_.clear();
        // record() reads no record at or past where_extent_, so resetting the mark retires every
        // cleared handle's record; spawn nulls records it skips (no memset of the whole array).
        where_extent_ = 0;
        template for (constexpr std::size_t i : std::views::iota(std::size_t{0}, std::size_t{component_count})) {
            using T = [:component_types[i]:];
            if constexpr (keyed<T> || is_relation<T> || info_of<T>.storage == backend_kind::event)
                std::get<i>(stores_).clear();
            if constexpr (tracked<T>)
                removals_[i].clear();
        }
        group_sizes_ = {};
        for (std::uint32_t k = 0; k < dynamic_.count(); ++k)
            if (dynamic_sparse_[k].is_open())
                dynamic_sparse_[k].clear();
        return {};
    }

    // Owning groups (schema group<Ts...>). Ts names a declared group (in any order).
    template <class... Ts> inline std::uint32_t group_size() const noexcept { return group_sizes_[group_index<Ts...>()]; }
    // fn(entity, Ts &...) over every entity holding all Ts: parallel dense arrays, no lookups.
    template <class... Ts, class Fn> inline void each_group(Fn &&fn) {
        constexpr std::uint32_t g = group_index<Ts...>();
        const std::uint32_t n = group_sizes_[g];
        using First = Ts...[0];
        const entity *handles = store<First>().handle_data();
        auto values = std::tuple{store<Ts>().value_data()...};
        enter_iteration();
        for (std::uint32_t k = 0; k < n; ++k)
            std::apply([&](auto *...v) { fn(handles[k], v[k]...); }, values);
        leave_iteration();
    }
    // fn(n, Ts *...) once, with the groups' dense prefixes (vectorizable bodies).
    template <class... Ts, class Fn> inline void each_group_chunk(Fn &&fn) {
        constexpr std::uint32_t g = group_index<Ts...>();
        enter_iteration();
        fn(group_sizes_[g], store<Ts>().value_data()...);
        leave_iteration();
    }

    // Frame boundary: event streams swap buffers and removal logs empty. Change ticks do not need it.
    inline void advance() noexcept {
        template for (constexpr std::size_t i : std::views::iota(std::size_t{0}, std::size_t{component_count})) {
            using T = [:component_types[i]:];
            if constexpr (info_of<T>.storage == backend_kind::event)
                std::get<i>(stores_).swap();
            if constexpr (tracked<T>)
                removals_[i].clear();
        }
    }

    // The world's instance of a resource component.
    template <class T> inline T &resource() noexcept {
        static_assert(info_of<T>.storage == backend_kind::singleton, "reisa: resource<T> needs [[=reisa::resource{}]]");
        return std::get<id_of<T>()>(stores_).value;
    }
    template <class T> inline const T &resource() const noexcept {
        static_assert(info_of<T>.storage == backend_kind::singleton, "reisa: resource<T> needs [[=reisa::resource{}]]");
        return std::get<id_of<T>()>(stores_).value;
    }

    // The backend of a non-table component, for iteration and statistics.
    template <class T> inline const store_t<T> &storage() const noexcept {
        static_assert(keyed<T>, "reisa: storage<T> is for components outside tables");
        return std::get<id_of<T>()>(stores_);
    }

    // A query over this world. The first call for a given set of table masks takes a cache
    // slot; later calls (and the query object itself) reuse it.
    template <class... Terms> inline ::reisa::query<world, Terms...> query() noexcept {
        const std::uint32_t s = queries_.slot(::reisa::query<world, Terms...>::table_masks);
        if (s == query_cache_set::none) [[unlikely]]
            report(error::capacity_exhausted, trace_kind::query_cache_full, queries_.capacity());
        return {*this, s};
    }

    // The trace reference given at open() (null by default). Code outside reisa reports through it
    // too, e.g. trace_kind::desync when two world hashes differ.
    inline const trace_ref &trace() const noexcept { return trace_; }

    inline world_stats stats() const noexcept {
        world_stats s{};
        s.entities = pool_.size();
        s.entity_capacity = pool_.capacity();
        s.tables = tables_.table_count();
        s.table_limit = tables_.options().max_tables;
        for (std::uint32_t t = 0; t < tables_.table_count(); ++t) {
            s.table_rows += tables_.header(t).rows;
            s.chunks += tables_.header(t).chunk_count;
        }
        s.table_bytes = tables_.committed_bytes();
        s.large_page_bytes = tables_.large_bytes();
        s.queries = queries_.size();
        s.query_limit = queries_.capacity();
        s.runtime_components = dynamic_.count();
        s.runtime_limit = dynamic_.capacity();
        s.tick = tick_;
        return s;
    }

    template <class T> inline reisa::backend_stats backend_stats() const noexcept {
        static_assert(entity_component<T>, "reisa: backend_stats is for entity components");
        reisa::backend_stats s{};
        if constexpr (in_table<T>) {
            for (std::uint32_t t = 0; t < tables_.table_count(); ++t)
                if (tables_.mask(t).test(id_of<T>()))
                    s.size += tables_.header(t).rows;
            s.capacity = pool_.capacity();
        } else {
            s = store<T>().stats();
        }
        if constexpr (counting_stats) {
            s.moves = counts_[id_of<T>()].moves;
            s.probes = counts_[id_of<T>()].probes;
        }
        return s;
    }

    // Shorthand for query<Terms...>().each_chunk(fn).
    template <class... Terms, class Fn> inline void each_chunk(Fn &&fn) { query<Terms...>().each_chunk(std::forward<Fn>(fn)); }

private:
    // Direct and deferred spawns differ only in table selection and how they supply values.
    template <class Values>
    inline result<entity> spawn_row(result<std::uint32_t> table, Values values) noexcept {
        if (!table) {
            report(table.error(), trace_kind::table_limit, tables_.options().max_tables);
            return std::unexpected(table.error());
        }
        const auto t = *table;
        const auto e = new_row(t)??;
        const auto row = where_[e.index()].at.row;
        const auto &h = tables_.header(t);
        const auto chunk = row >> h.shift;
        const auto rows = 1u << h.shift;
        auto *base = h.base + std::size_t{chunk} * h.stride;
        result<void> stored{};
        values([&]<class T>(const T &value) noexcept {
            if constexpr (in_table<T>) {
                constexpr auto id = id_of<T>();
                if constexpr (info_of<T>.track_changes) tables_.stamp_added(t, chunk, id, tick_);
                if constexpr (info_of<T>.track_rows) tables_.stamp_row(t, row, id, tick_);
                if constexpr (!info_of<T>.empty) {
                    auto view = make_columns<T, info_of<T>.kind, false>(base + tables_.offset(t, id), rows);
                    detail::transfer_row<true>(value, view, row & (rows - 1));
                }
            } else if (stored)
                stored = insert_backend(e, value);
        });
        if (stored) return e;
        (void)destroy(e);
        return std::unexpected(stored.error());
    }

    template <class T> inline result<void> insert_backend(entity e, const T &value) noexcept {
        store<T>().insert(e, value)??;
        group_enter<T>(e);
        return {};
    }

    // Both typed and runtime components relocate the displaced row before
    // publishing the new location. Sparse components never enter this path.
    [[gnu::always_inline]] inline result<location> change_table(entity e, location from, std::uint32_t c, bool add) noexcept {
        auto moved = tables_.transition(e,from,c,add) ?? [&](error why) {
            if (why!=error::already_present && why!=error::component_missing)
                report(why, trace_kind::table_limit, tables_.options().max_tables, c, e);
            return why;
        };
        relocate(moved.filled,from);
        where_[e.index()].at=moved.to;
        return moved.to;
    }
    inline void stamp_added(location at, std::uint32_t c) noexcept {
        tables_.stamp_added(at.table,at.row >> tables_.header(at.table).shift,c,tick_);
    }

    inline const detail::entity_record *record(entity e) const noexcept {
        const std::uint32_t i = e.index();
        if (i >= where_extent_)
            return nullptr;
        const detail::entity_record *r = where_.data() + i;
        return r->handle == e ? r : nullptr;
    }

    template <class T> inline store_t<T> &store() noexcept { return std::get<id_of<T>()>(stores_); }
    template <class T> inline const store_t<T> &store() const noexcept { return std::get<id_of<T>()>(stores_); }

    static constexpr auto declared_groups = std::define_static_array(detail::groups_of(^^Schema));
    template <class T> static constexpr std::uint32_t group_of = detail::group_of(^^Schema, ^^T);
    template <class... Ts> static consteval std::uint32_t group_index() {
        constexpr std::uint32_t g = group_of<Ts...[0]>;
        static_assert(g != ~0u, "reisa: each_group<Ts...> names a schema group<Ts...>");
        static_assert(((group_of<Ts> == g) && ...) &&
                          sizeof...(Ts) == std::meta::template_arguments_of(declared_groups[g]).size(),
                      "reisa: each_group<Ts...> names exactly the members of one group<Ts...>");
        return g;
    }
    template <class G> struct group_ops;
    template <class... Ts> struct group_ops<group<Ts...>> {
        static_assert(((info_of<Ts>.storage == backend_kind::sparse_set) && ...),
                      "reisa: group<Ts...> members are sparse_set components");
        static inline bool all(world &w, entity e) noexcept { return (w.store<Ts>().contains(e) && ...); }
        static inline std::uint32_t slot(world &w, entity e) noexcept {
            return w.store<Ts...[0]>().slot_of(e);
        }
        static inline void swap_to(world &w, entity e, std::uint32_t to) noexcept {
            (w.store<Ts>().swap_slots(w.store<Ts>().slot_of(e), to), ...);
        }
        // Restore: members are the prefix of the first store that holds every Ts.
        static inline std::uint32_t count(world &w) noexcept {
            auto &first = w.store<Ts...[0]>();
            std::uint32_t n = 0;
            while (n < first.size() && all(w, first.handle_data()[n]))
                ++n;
            return n;
        }
    };
    template <class T> inline void group_enter(entity e) noexcept {
        if constexpr (group_of<T> != ~0u) {
            using G = typename[:declared_groups[group_of<T>]:];
            std::uint32_t &n = group_sizes_[group_of<T>];
            if (group_ops<G>::all(*this, e) && group_ops<G>::slot(*this, e) >= n)
                group_ops<G>::swap_to(*this, e, n++);
        }
    }
    template <class T> inline void group_leave(entity e) noexcept {
        if constexpr (group_of<T> != ~0u) {
            using G = typename[:declared_groups[group_of<T>]:];
            std::uint32_t &n = group_sizes_[group_of<T>];
            if (group_ops<G>::all(*this, e) && group_ops<G>::slot(*this, e) < n)
                group_ops<G>::swap_to(*this, e, --n);
        }
    }
    inline void recount_groups() noexcept {
        std::size_t k = 0;
        template for (constexpr std::meta::info g : declared_groups)
            group_sizes_[k++] = group_ops<typename[:g:]>::count(*this);
    }

    template <class A> struct archetype_mask;
    template <class... Ts> struct archetype_mask<archetype<Ts...>> {
        static inline component_mask get() noexcept {
            component_mask m{};
            ((in_table<Ts> ? m.set(id_of<Ts>()) : void()), ...);
            return m;
        }
    };
    inline result<void> build_archetypes() noexcept {
        static constexpr auto declared = std::define_static_array(detail::archetypes_of(^^Schema));
        std::array<std::uint32_t, declared.size()> ids{};
        std::size_t k = 0;
        template for (constexpr std::meta::info a : declared) {
            ids[k++] = tables_.find_or_create(archetype_mask<typename[:a:]>::get())??;
        }
        for (std::size_t i = 0; i < ids.size(); ++i)
            for (std::size_t j = 0; j < ids.size(); ++j)
                tables_.link(ids[i], ids[j]);
        return {};
    }

    inline result<std::uint32_t> cached_table(const component_mask &mask, std::uint32_t slot) noexcept {
        const std::uint32_t t = spawn_tables_[slot];
        if (t < tables_.table_count() && tables_.mask(t) == mask) [[likely]]
            return t;
        auto found = tables_.find_or_create(mask);
        if (found)
            spawn_tables_[slot] = *found;
        return found;
    }

    [[gnu::noinline]] void erase_runtime_sparse(entity e) noexcept {
        for (std::uint32_t k = 0; k < dynamic_.count(); ++k)
            if (byte_sparse_set &s = dynamic_sparse_[k]; s.is_open() && s.contains(e))
                (void)s.erase(e);
    }

    // Records beyond where_extent_ may occupy uncommitted pages.
    [[gnu::noinline]] result<void> extend_records(std::uint32_t i) noexcept {
        if (i >= where_.committed())
            where_.ensure(i + std::size_t{1})??;
        if (i > where_extent_)
            std::memset(static_cast<void *>(where_.data() + where_extent_), 0,
                        std::size_t{i - where_extent_} * sizeof(detail::entity_record));
        where_extent_ = i + 1;
        return {};
    }

    inline bool rebuild_locations() noexcept {
        if (!where_.ensure(pool_.extent()))
            return false;
        const auto extent = static_cast<std::uint32_t>(where_.committed());
        detail::entity_record *where = where_.data();
        std::uint32_t found = 0;
        for (std::uint32_t i = 0; i < extent; ++i)
            where[i] = {entity::null(), {}};
        for (std::uint32_t t = 0; t < tables_.table_count(); ++t) {
            const table_header &h = tables_.header(t);
            for (std::uint32_t c = 0; c * (1u << h.shift) < h.rows; ++c) {
                const entity *ents = tables_.entities(t, c);
                const std::uint32_t first = c << h.shift;
                const std::uint32_t n = std::min(1u << h.shift, h.rows - first);
                for (std::uint32_t r = 0; r < n; ++r) {
                    if (!pool_.alive(ents[r]) || !where[ents[r].index()].handle.is_null()) return false;
                    where[ents[r].index()] = {ents[r], {t, first + r}};
                    ++found;
                }
            }
        }
        where_extent_ = extent;
        return found == pool_.size();
    }

    // Run bookkeeping for queries. Atomic because the systems of one schedule wave run queries
    // concurrently. The compiler verifies that bookkeeping writes stay on this world.
    [[=std::meta::effects::modifies_object]] inline void enter_iteration() noexcept {
        std::atomic_ref<std::uint32_t>(iterating_).fetch_add(1, std::memory_order_relaxed);
    }
    [[=std::meta::effects::modifies_object]] inline void leave_iteration() noexcept {
        std::atomic_ref<std::uint32_t>(iterating_).fetch_sub(1, std::memory_order_relaxed);
    }
    [[=std::meta::effects::modifies_object]] inline void finish_query() noexcept {
        if (in_wave_) {
            std::atomic_ref(wave_change_).store(true, std::memory_order_relaxed);
            return;
        }
        if (iterating()) return;
        if (tick_ == std::numeric_limits<change_tick>::max()) tick_ = queries_.rebase(tables_);
        else ++tick_;
    }

    // Reports a failed structural call: commit failures as commit_failed, exhausted capacities as
    // `on_capacity` (other errors are the caller's to see; they are not events).
    inline void report(error e, trace_kind on_capacity, std::uint64_t value, std::uint32_t component = ~0u,
                       entity target = entity::null()) const noexcept {
        if (!trace_)
            return;
        if (e == error::commit_failed)
            trace_.on_trace({trace_kind::commit_failed, component, target, value});
        else if (e == error::capacity_exhausted)
            trace_.on_trace({on_capacity, component, target, value});
    }

    inline void relocate(entity filled, location hole) noexcept {
        if (!filled.is_null())
            where_[filled.index()].at = hole;
    }

    // Typed row access goes through the generated column view, so every field address is the
    // chunk base plus compile-time strides (no run-time layout switch).
    template <class T, bool Const>
    inline columns_t<T, info_of<T>.kind, Const> row_view(std::uint32_t t, std::uint32_t row) const noexcept {
        const table_header &h = tables_.header(t);
        return make_columns<T, info_of<T>.kind, Const>(tables_.chunk(t, row >> h.shift) + tables_.offset(t, id_of<T>()),
                                                       1u << h.shift);
    }

    template <class T, bool Stamp> struct aos_cursor {
        world *w;
        std::uint32_t table = ~0u;
        std::byte *base = nullptr;
        std::size_t stride = 0;
        std::uint32_t shift = 0;
        bool present = false;
        inline T *address(location at) noexcept {
            if (at.table != table) [[unlikely]] {
                table = at.table;
                const std::uint32_t off = w->tables_.offset(at.table, id_of<T>());
                present = off != table_store::absent;
                const table_header &h = w->tables_.header(at.table);
                base = h.base + (present ? off : 0);
                stride = h.stride;
                shift = h.shift;
            }
            if (!present)
                return nullptr;
            const std::uint32_t chunk = at.row >> shift;
            if constexpr (Stamp && info_of<T>.track_changes)
                w->tables_.stamp_changed(at.table, chunk, id_of<T>(), w->tick_);
            if constexpr (Stamp && info_of<T>.track_rows)
                w->tables_.stamp_row(at.table, at.row, id_of<T>(), w->tick_);
            return reinterpret_cast<T *>(base + std::size_t{chunk} * stride) + (at.row & ((1u << shift) - 1));
        }
    };

    template <class T, bool Adding = false>
    inline void write_component(std::uint32_t t, std::uint32_t row, const T &value) noexcept {
        if constexpr (info_of<T>.track_changes && !Adding)
            tables_.stamp_changed(t, row >> tables_.header(t).shift, id_of<T>(), tick_);
        if constexpr (info_of<T>.track_rows)
            tables_.stamp_row(t, row, id_of<T>(), tick_);
        if constexpr (!info_of<T>.empty)
            detail::transfer_row<true>(value, row_view<T, false>(t, row), row & ((1u << tables_.header(t).shift) - 1));
    }

    template <class T> inline T read_component(std::uint32_t t, std::uint32_t row) const noexcept {
        T value{};
        if constexpr (!info_of<T>.empty)
            detail::transfer_row<false>(value, row_view<T, true>(t, row), row & ((1u << tables_.header(t).shift) - 1));
        return value;
    }

    trace_ref trace_;
    startup_array<component_info> infos_;
    detail::dynamic_registry dynamic_;
    startup_array<byte_sparse_set> dynamic_sparse_; // per runtime id; open for sparse_set ones
    entity_pool pool_;
    table_store tables_;
    startup_array<component_mask> import_masks_;
    slab<detail::entity_record> where_;
    std::uint32_t where_extent_ = 0; // records below it are valid (live handle or null)
    stores_type stores_;
    query_cache_set queries_;
    std::array<removal_log, component_count> removals_{};
    std::array<std::uint32_t, declared_groups.size()> group_sizes_{};
    bool in_wave_ = false, wave_change_ = false;
    change_tick tick_ = 1;
    std::array<std::uint32_t, 64> spawn_tables_{}; // cached_table's direct-mapped cache
    alignas(4) std::uint32_t iterating_ = 0; // atomic_ref'd: queries in one wave run concurrently
    struct op_counts {
        std::uint64_t moves = 0, probes = 0;
    };
    struct no_counts {};
    // Mutable: get and has are const. Not atomic: per-entity calls are single-threaded (the
    // iterating() contract), and the counters are diagnostics.
    [[no_unique_address]] mutable std::conditional_t<counting_stats, std::array<op_counts, component_count>, no_counts> counts_{};
    template <class T> inline void count_probe() const noexcept {
        if constexpr (counting_stats)
            ++counts_[id_of<T>()].probes;
    }
    template <class T> inline void count_move() noexcept {
        if constexpr (counting_stats)
            ++counts_[id_of<T>()].moves;
    }
};
}
