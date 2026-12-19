export module reisa:meta;
import hoshino;
import std;
import :core;

export namespace reisa {
enum class layout : std::uint8_t { soa, aos, aosoa, split };

// Per-component layout annotations (P3394): struct [[=reisa::aosoa{}]] Position { ... };
struct soa {};
struct aos {};
struct aosoa {};
struct cold {};

struct replicated {};

// Per-component storage annotations. An explicit annotation always wins over inference.
struct sparse_set {};  // packed sparse set: cheap add/remove, no row moves
struct rare {};        // 64-slot paged directory: components held by under 1% of entities
struct resource {};    // one instance per world (clocks, RNG state, configuration)
struct fragmenting {}; // an empty type that keys archetypes instead of living in a bitset
struct backend {
    std::meta::info store;
};
// An event type: [[=reisa::event{4096}]] gives the world one event_stream<T> holding up to that
// many events per frame. Not entity-keyed.
struct event {
    std::uint32_t capacity;
};
struct relation {
    std::uint32_t max_depth = 64;
    bool exclusive = true;
    std::uint32_t max_edges = 0;
};
struct track_changes {};
struct track_rows {};
struct track_removals {
    std::uint32_t capacity;
};

// AoS keeps random whole-component reads local. Use SoA for partial reads.
inline constexpr layout default_layout = layout::aos;

// A schema element that changes the default layout of one world (used by the benchmarks to run
// the same components in every layout).
template <layout L> struct layout_default {};

inline constexpr std::size_t max_fields = 32;
inline constexpr std::size_t aosoa_block = 16;

enum class backend_kind : std::uint8_t { table, sparse_set, paged, tag, singleton, event, relation, user };

// Which storage-inference rule chose the backend and layout (explain_layout prints it).
enum class inference_rule : std::uint8_t {
    annotated_backend, // backend{...}
    annotated_storage, // sparse_set, rare, resource, event
    empty_tag,         // empty type -> tag
    fragmenting_tag,   // empty + fragmenting -> table
    wide_component,    // > 64 bytes or > 8 fields -> table + aos
    table_default,     // table + the annotated or default layout
    system_filtered,   // empty, a listed system filters on it -> fragmenting
    never_read,        // data, no listed system names it -> sparse_set
};

// What the schema's systems<...> list says about one component (world.cppm reads the listed
// template systems' signatures). Default: no systems listed, so no inference.
struct inference_hints {
    bool listed = false;     // the schema lists its systems
    bool exclusive = false;  // some listed system takes the whole world (it may touch anything)
    bool filtered = false;   // a listed system has with<T> or without<T>
    bool referenced = false; // a listed system has a data term on T (read, write, optional, changed, added)
};

struct field_info {
    std::uint32_t offset; // in T
    std::uint32_t size;
    // Position in the region's row plan: soa and aosoa, the sum of the sizes of the columns before
    // this one (hot columns first); split, the offset in the hot row (hot fields) or the cold prefix.
    std::uint32_t prefix;
    bool cold = false;
};

struct component_info {
    std::uint32_t size = 0;
    std::uint32_t align = 1;
    layout kind = layout::soa;
    backend_kind storage = backend_kind::table;
    inference_rule rule = inference_rule::table_default;
    bool empty = false;
    std::uint8_t field_count = 0;
    std::uint32_t event_capacity = 0;   // events per frame (event components)
    std::uint32_t relation_depth = 0;   // max_depth (exclusive relation types)
    bool relation_exclusive = true;     // relation types: exclusive (hierarchy) or pairs
    std::uint32_t relation_edges = 0;   // max_edges (non-exclusive relation types; 0: 4 per entity)
    std::uint32_t removal_capacity = 0; // removal log entries per frame; 0 = not tracked
    bool track_changes = false;         // writes stamp change ticks
    bool track_rows = false;            // and per-row ticks (a hidden column in the chunk)
    bool replicated = false;            // [[=reisa::replicated{}]] (reisa.sunna)
    std::uint32_t hot_size = 0;         // split: bytes of one hot row (aligned); the cold columns follow
    std::uint32_t row_bytes = 0;        // bytes per row in a table region (size, or hot_size + cold bytes)
    std::array<field_info, max_fields> fields{};
};

namespace detail {
consteval bool has_annotation(std::meta::info r, std::meta::info type) {
    return !std::meta::annotations_of_with_type(r, type).empty();
}

consteval std::vector<std::meta::info> fields_of(std::meta::info t) {
    return std::meta::nonstatic_data_members_of(t, std::meta::access_context::unchecked());
}

// Every field of t placed for layout L (uncapped; component_info keeps the first max_fields):
// soa/aosoa prefixes put the hot columns first, split packs the hot fields with their alignment.
struct field_plan {
    std::vector<field_info> fields;
    std::uint32_t hot_size = 0;
    std::uint32_t row_bytes = 0;
};
consteval field_plan plan_fields(std::meta::info t, layout l) {
    using namespace std::meta;
    field_plan p;
    std::uint32_t total = 0, hot = 0, hot_align = 1;
    for (info m : fields_of(t)) {
        const auto size = static_cast<std::uint32_t>(size_of(type_of(m)));
        const bool c = has_annotation(m, ^^cold);
        p.fields.push_back({static_cast<std::uint32_t>(offset_of(m).bytes), size, 0, c});
        total += size;
        if (!c)
            hot += size;
    }
    std::uint32_t at_hot = 0, at_cold = 0;
    for (std::size_t i = 0; info m : fields_of(t)) {
        field_info &f = p.fields[i++];
        if (l == layout::split && !f.cold) {
            const auto a = static_cast<std::uint32_t>(alignment_of(type_of(m)));
            at_hot = (at_hot + a - 1) / a * a;
            f.prefix = at_hot;
            at_hot += f.size;
            hot_align = std::max(hot_align, a);
        } else if (l == layout::split) {
            f.prefix = at_cold;
            at_cold += f.size;
        } else {
            f.prefix = f.cold ? hot + at_cold : at_hot; // hot columns, then cold ones
            (f.cold ? at_cold : at_hot) += f.size;
        }
    }
    p.hot_size = l == layout::split ? (at_hot + hot_align - 1) / hot_align * hot_align : 0;
    p.row_bytes = l == layout::split ? p.hot_size + at_cold : static_cast<std::uint32_t>(size_of(t));
    (void)total;
    return p;
}

// The user backend template named by [[=reisa::backend{...}]], or the null reflection.
consteval std::meta::info user_backend_of(std::meta::info t) {
    if (auto tag = std::meta::annotation_of<backend>(t))
        return tag->store;
    return std::meta::info{};
}

// Structural fingerprint: nested names, offsets, extents and enumerators, even when the byte
// count stays fixed.
consteval std::uint64_t schema_id(std::meta::info type) { return hoshino::fingerprint_of(type); }

// Component fields: hoshino's byte-image rules with bool and floats allowed, worded for reisa.
inline constexpr hoshino::wire_policy component_policy{.allow_bool = true, .require_marker = false};
consteval void validate_field(std::meta::info member) {
    using namespace std::meta;
    using enum hoshino::wire_fault;
    if (is_bit_field(member)) reject("reisa: a component cannot have bit-fields", member);
    const auto found = hoshino::wire_check(type_of(member), component_policy);
    match (found.fault) {
        case none => {}
        case pointer => reject("reisa: a component cannot hold pointers or references; store reisa::entity handles", member);
        case union_type => reject("reisa: nested unions do not have a canonical representation", member);
        case base => reject("reisa: a component cannot have base classes", member);
        case bit_field => reject("reisa: a component cannot have bit-fields", member);
        case padding => reject("reisa: a component cannot have padding bytes", member);
        case _ => reject("reisa: a component field: " + found.why, member);
    };
}

consteval component_info describe_component(std::meta::info t, layout world_default, inference_hints hints = {}) {
    using namespace std::meta;
    if (!is_class_type(t) || is_union_type(t))
        reject("reisa: a component must be a class type", t);
    if (!is_trivially_copyable_type(t) || !is_implicit_lifetime_type(t))
        reject("reisa: a component must be trivially copyable (snapshots copy its bytes)", t);
    if (alignment_of(t) > cache_line)
        reject("reisa: a component cannot be aligned to more than 64 bytes", t);
    if (!bases_of(t, access_context::unchecked()).empty())
        reject("reisa: a component cannot have base classes (fields are found by reflection)", t);

    component_info ci;
    ci.size = static_cast<std::uint32_t>(size_of(t));
    ci.align = static_cast<std::uint32_t>(alignment_of(t));
    ci.empty = is_empty_type(t);
    const auto members = fields_of(t);

    const int stores = (user_backend_of(t) != info{}) + has_annotation(t, ^^sparse_set) + has_annotation(t, ^^rare) +
                       has_annotation(t, ^^resource) + has_annotation(t, ^^event) + has_annotation(t, ^^relation);
    if (stores > 1)
        reject("reisa: a component takes at most one storage annotation (backend, sparse_set, rare, resource, event or "
               "relation)",
               t);
    if (auto tag = annotation_of<track_removals>(t))
        ci.removal_capacity = tag->capacity;
    if (has_annotation(t, ^^track_removals) && ci.removal_capacity == 0)
        reject("reisa: track_removals needs a capacity above zero", t);
    if (has_annotation(t, ^^track_removals) &&
        (has_annotation(t, ^^resource) || has_annotation(t, ^^event) || has_annotation(t, ^^relation)))
        reject("reisa: track_removals applies to entity-keyed components", t);
    ci.track_rows = has_annotation(t, ^^track_rows);
    ci.track_changes = ci.track_rows || has_annotation(t, ^^track_changes);
    ci.replicated = has_annotation(t, ^^replicated);
    if (ci.replicated && stores != 0 && !has_annotation(t, ^^sparse_set) && !has_annotation(t, ^^resource))
        reject("reisa: a replicated component uses table or sparse_set storage or a fixed resource", t);
    if (has_annotation(t, ^^fragmenting) && (!ci.empty || stores != 0))
        reject("reisa: fragmenting applies to empty types stored in tables only", t);
    if (user_backend_of(t) != info{}) {
        ci.storage = backend_kind::user;
        ci.rule = inference_rule::annotated_backend;
    } else if (has_annotation(t, ^^sparse_set)) {
        ci.storage = backend_kind::sparse_set;
        ci.rule = inference_rule::annotated_storage;
    } else if (has_annotation(t, ^^rare)) {
        ci.storage = backend_kind::paged;
        ci.rule = inference_rule::annotated_storage;
    } else if (has_annotation(t, ^^resource)) {
        if (ci.empty && ci.replicated) reject("reisa: replicated resources must be nonempty",t);
        ci.storage = backend_kind::singleton;
        ci.rule = inference_rule::annotated_storage;
    } else if (has_annotation(t, ^^event)) {
        ci.storage = backend_kind::event;
        ci.rule = inference_rule::annotated_storage;
        ci.event_capacity = annotation_of<event>(t)->capacity;
        if (ci.event_capacity == 0)
            reject("reisa: an event stream needs a capacity above zero", t);
    } else if (has_annotation(t, ^^relation)) {
        ci.storage = backend_kind::relation;
        ci.rule = inference_rule::annotated_storage;
        const auto r = *annotation_of<relation>(t);
        if (!ci.empty)
            reject("reisa: a relation type is an empty struct (the pair carries no payload yet)", t);
        if (r.max_depth == 0 || r.max_depth > 256)
            reject("reisa: relation max_depth must be within 1..256", t);
        ci.relation_depth = r.max_depth;
        ci.relation_exclusive = r.exclusive;
        ci.relation_edges = r.max_edges;
    } else if (ci.empty && has_annotation(t, ^^replicated)) {
        // A replicated tag keys archetypes: the bridge copies presence, and a bitset tag store
        // is not one of the fixed layouts replication allows.
        ci.storage = backend_kind::table;
        ci.rule = inference_rule::fragmenting_tag;
    } else if (ci.empty) {
        const bool frag = has_annotation(t, ^^fragmenting) || hints.filtered;
        ci.storage = frag ? backend_kind::table : backend_kind::tag;
        ci.rule = has_annotation(t, ^^fragmenting) ? inference_rule::fragmenting_tag
                  : frag                           ? inference_rule::system_filtered
                                                   : inference_rule::empty_tag;
    } else if (hints.listed && !hints.exclusive && !hints.referenced && !hints.filtered && !ci.track_changes &&
               !has_annotation(t, ^^soa) && !has_annotation(t, ^^aos) && !has_annotation(t, ^^aosoa)) {
        ci.storage = backend_kind::sparse_set;
        ci.rule = inference_rule::never_read;
    } else if (ci.size > cache_line || members.size() > 8) {
        ci.rule = inference_rule::wide_component;
    }

    // Layout. Only table components have a choice: the other backends store whole structs.
    const int marks = has_annotation(t, ^^soa) + has_annotation(t, ^^aos) + has_annotation(t, ^^aosoa);
    if (marks > 1)
        reject("reisa: a component takes at most one layout annotation (soa, aos or aosoa)", t);
    if (ci.storage != backend_kind::table) {
        if (has_annotation(t, ^^soa) || has_annotation(t, ^^aosoa))
            reject("reisa: only table components take a soa or aosoa layout; other backends store whole structs", t);
        ci.kind = layout::aos;
    } else {
        ci.kind = has_annotation(t, ^^soa)                   ? layout::soa
                  : has_annotation(t, ^^aos)                 ? layout::aos
                  : has_annotation(t, ^^aosoa)               ? layout::aosoa
                  : ci.rule == inference_rule::wide_component ? layout::aos
                                                              : world_default;
        bool any_cold = false;
        for (info m : members)
            any_cold |= has_annotation(m, ^^cold);
        if (any_cold && ci.kind == layout::aosoa)
            reject("reisa: [[=reisa::cold{}]] fields need an aos or soa component (aosoa blocks hold every field)", t);
        if (any_cold && ci.kind == layout::aos)
            ci.kind = layout::split;
    }
    const field_plan plan = plan_fields(t, ci.kind);
    ci.hot_size = plan.hot_size;
    ci.row_bytes = ci.empty ? 0 : plan.row_bytes;

    std::uint32_t prefix = 0;
    if (members.size() > max_fields && ci.kind != layout::aos)
        reject("reisa: a component with more than 32 fields must be stored aos", t);
    for (info m : members) {
        validate_field(m);
        if (offset_of(m).bytes != prefix) reject("reisa: a component cannot have padding bytes", m);
        const info ft = type_of(m);
        if (ci.field_count < max_fields) {
            ci.fields[ci.field_count] = plan.fields[ci.field_count];
            ++ci.field_count;
        }
        prefix += static_cast<std::uint32_t>(size_of(ft));
    }
    if (!ci.empty && prefix != ci.size)
        reject("reisa: a component cannot have padding bytes (hashes and deltas read every byte); "
               "add an explicit std::byte padding member",
               t);
    if (ci.empty)
        ci.field_count = 0;
    if (ci.track_changes && ci.storage != backend_kind::table)
        reject("reisa: track_changes applies to table components (ticks are per chunk)", t);
    return ci;
}

consteval std::string_view backend_name(backend_kind k) {
    return match (k) -> std::string_view {
        case backend_kind::table => "table";
        case backend_kind::sparse_set => "sparse_set";
        case backend_kind::paged => "paged";
        case backend_kind::tag => "tag";
        case backend_kind::singleton => "singleton";
        case backend_kind::event => "event_stream";
        case backend_kind::relation => "relation";
        case backend_kind::user => "user";
    };
}
consteval std::string_view layout_name(layout l) {
    return match (l) -> std::string_view {
        case layout::soa => "soa";
        case layout::aos => "aos";
        case layout::aosoa => "aosoa";
        case layout::split => "aos + cold columns";
    };
}
consteval std::string_view rule_text(inference_rule r) {
    return match (r) -> std::string_view {
        case inference_rule::annotated_backend => "annotated backend{...}";
        case inference_rule::annotated_storage => "storage annotation";
        case inference_rule::empty_tag => "empty type: non-fragmenting tag";
        case inference_rule::fragmenting_tag => "empty type annotated fragmenting: archetype key";
        case inference_rule::wide_component => "wider than 64 bytes or more than 8 fields: aos; consider splitting cold fields";
        case inference_rule::table_default => "data component: table with the annotated or default layout";
        case inference_rule::system_filtered => "empty type a listed system filters on: fragmenting archetype key";
        case inference_rule::never_read => "data component no listed system names: sparse_set";
    };
}
}

template <class T, layout Default = default_layout>
inline constexpr component_info component_info_v = detail::describe_component(^^T, Default);

namespace detail {
consteval std::string_view explain_text(std::meta::info t, const component_info &ci) {
    return std::define_static_string(std::format("{}: {}, {} ({})", std::meta::identifier_of(t),
                                                 backend_name(ci.storage), layout_name(ci.kind), rule_text(ci.rule)));
}
}
// Without a schema: a world whose schema lists systems may decide differently (world::explain<T>).
template <class T, layout Default = default_layout> consteval std::string_view explain_layout() {
    return detail::explain_text(^^T, component_info_v<T, Default>);
}

enum class field_kind : std::uint8_t { u8, i8, u16, i16, u32, i32, u64, i64, f32, f64, entity, bytes };

// Bytes of one field of kind k (0 for bytes: the field_desc gives the size).
constexpr std::uint32_t field_kind_size(field_kind k) noexcept {
    return match (k) -> std::uint32_t {
        case field_kind::u8 => 1u;
        case field_kind::i8 => 1u;
        case field_kind::u16 => 2u;
        case field_kind::i16 => 2u;
        case field_kind::u32 => 4u;
        case field_kind::i32 => 4u;
        case field_kind::u64 => 8u;
        case field_kind::i64 => 8u;
        case field_kind::f32 => 4u;
        case field_kind::f64 => 8u;
        case field_kind::entity => 8u;
        case field_kind::bytes => 0u;
    };
}

struct field_description {
    const char *name;
    const char *type; // the field's type as written by the compiler
    field_kind kind;  // bytes for anything that is not a scalar or an entity
    std::uint32_t offset;
    std::uint32_t size;
};
struct component_description {
    const char *name;
    std::uint32_t size;
    std::uint32_t align;
    layout kind;
    backend_kind storage;
    inference_rule rule;
    bool empty;
    bool track_changes;
    std::uint32_t event_capacity;
    std::uint32_t relation_depth;
    std::uint32_t removal_capacity;
    std::span<const field_description> fields;
    std::span<const char *const> annotations; // each annotation of T, as the compiler prints it
    std::string_view explain;                 // explain_layout<T>()
};

namespace detail {
consteval field_kind field_kind_of(std::meta::info t) {
    t = std::meta::dealias(std::meta::remove_cv(t));
    // Compared after dealias, so the fixed-width aliases land here; LLP64: long is 32 bits on
    // Windows, so it is listed beside int.
    if (t == ^^unsigned char) return field_kind::u8;
    if (t == ^^signed char) return field_kind::i8;
    if (t == ^^unsigned short) return field_kind::u16;
    if (t == ^^short) return field_kind::i16;
    if (t == ^^unsigned int || t == ^^unsigned long) return field_kind::u32;
    if (t == ^^int || t == ^^long) return field_kind::i32;
    if (t == ^^unsigned long long) return field_kind::u64;
    if (t == ^^long long) return field_kind::i64;
    if (t == ^^float) return field_kind::f32;
    if (t == ^^double) return field_kind::f64;
    if (t == ^^entity) return field_kind::entity;
    return field_kind::bytes;
}
consteval const char *name_of(std::meta::info r) {
    return std::define_static_string(std::meta::has_identifier(r) ? std::meta::identifier_of(r) : std::meta::display_string_of(r));
}
}

template <class T, layout Default = default_layout> consteval component_description describe() {
    constexpr component_info ci = component_info_v<T, Default>;
    std::vector<field_description> fields;
    for (std::meta::info m : detail::fields_of(^^T))
        fields.push_back({detail::name_of(m), std::define_static_string(std::meta::display_string_of(std::meta::type_of(m))),
                          detail::field_kind_of(std::meta::type_of(m)), static_cast<std::uint32_t>(std::meta::offset_of(m).bytes),
                          static_cast<std::uint32_t>(std::meta::size_of(m))});
    std::vector<const char *> notes;
    for (std::meta::info a : std::meta::annotations_of(^^T))
        notes.push_back(std::define_static_string(std::meta::display_string_of(a)));
    return {detail::name_of(^^T), static_cast<std::uint32_t>(sizeof(T)), static_cast<std::uint32_t>(alignof(T)), ci.kind,
            ci.storage, ci.rule, ci.empty, ci.track_changes, ci.event_capacity, ci.relation_depth, ci.removal_capacity,
            std::define_static_array(fields), std::define_static_array(notes), explain_layout<T, Default>()};
}

// Calls f(name, member) for every field of `value`, in declaration order (editors, overlays, and
// the stats structs: world_stats, backend_stats).
template <class T, class F> constexpr void for_each_field(T &value, F &&f) {
    template for (constexpr auto m : std::meta::nonstatic_data_members_of(
                      ^^std::remove_const_t<T>, std::meta::access_context::current())) {
        f(std::string_view{std::meta::identifier_of(m)}, value.[:m:]);
    }
}

template <class F, layout L, std::size_t Row, class Owner> struct field_column;

template <class F, std::size_t Row, class Owner> struct field_column<F, layout::soa, Row, Owner> {
    [[=std::meta::effects::region{^^Owner}]] F *__restrict p;
    inline F &operator[](std::size_t i) const noexcept { return p[i]; }
};
template <class F, std::size_t Row, class Owner> struct field_column<F, layout::aos, Row, Owner> {
    [[=std::meta::effects::region{^^Owner}]] std::conditional_t<std::is_const_v<F>, const std::byte, std::byte> *__restrict p;
    inline F &operator[](std::size_t i) const noexcept { return *reinterpret_cast<F *>(p + i * Row); }
};
template <class F, std::size_t Row, class Owner> struct field_column<F, layout::aosoa, Row, Owner> {
    [[=std::meta::effects::region{^^Owner}]] std::conditional_t<std::is_const_v<F>, const std::byte, std::byte> *__restrict p;
    inline F &operator[](std::size_t i) const noexcept {
        return *reinterpret_cast<F *>(p + (i / aosoa_block) * (aosoa_block * Row) +
                                      (i % aosoa_block) * sizeof(std::remove_const_t<F>));
    }
};

template <class T, layout L, bool Const> struct columns {
    struct type;
    consteval {
        using namespace std::meta;
        std::vector<info> specs;
        const std::size_t hot = detail::plan_fields(^^T, L).hot_size;
        for (info f : detail::fields_of(^^T)) {
            info ft = type_of(f);
            if (Const)
                ft = add_const(ft);
            // split: hot fields are aos over the hot row, cold fields are soa columns.
            const bool c = L == layout::split && detail::has_annotation(f, ^^cold);
            const layout fl = L != layout::split ? L : c ? layout::soa : layout::aos;
            const std::size_t row = L == layout::split ? hot : sizeof(T);
            specs.push_back(data_member_spec(
                substitute(^^field_column, {ft, reflect_constant(fl), reflect_constant(row), ^^T}),
                {.name = identifier_of(f)}));
        }
        define_aggregate(^^type, specs);
    }
};
template <class T, layout L, bool Const> using columns_t = typename columns<T, L, Const>::type;


template <class T, layout L, bool Const>
inline columns_t<T, L, Const> make_columns(std::conditional_t<Const, const std::byte, std::byte> *region,
                                           std::uint32_t rows, std::uint32_t first = 0) noexcept {
    constexpr auto fields = std::define_static_array(detail::plan_fields(^^T, L).fields);
    constexpr auto members = std::define_static_array(detail::fields_of(^^columns_t<T, L, Const>));
    columns_t<T, L, Const> c;
    template for (constexpr std::size_t i : std::views::iota(std::size_t{0}, members.size())) {
        constexpr std::meta::info m = members[i];
        using column = [:std::meta::type_of(m):];
        if constexpr (L == layout::soa) {
            using F = std::remove_pointer_t<decltype(column::p)>;
            c.[:m:].p = reinterpret_cast<F *>(region + std::size_t{fields[i].prefix} * rows) + first;
        } else if constexpr (L == layout::aos) {
            c.[:m:].p = region + fields[i].offset + std::size_t{first} * sizeof(T);
        } else if constexpr (L == layout::split) {
            constexpr std::uint32_t hot = detail::plan_fields(^^T, L).hot_size;
            if constexpr (fields[i].cold) {
                using F = std::remove_pointer_t<decltype(column::p)>;
                c.[:m:].p = reinterpret_cast<F *>(region + std::size_t{hot} * rows + std::size_t{fields[i].prefix} * rows) + first;
            } else {
                c.[:m:].p = region + fields[i].prefix + std::size_t{first} * hot;
            }
        } else {
            c.[:m:].p = region + std::size_t{fields[i].prefix} * aosoa_block;
        }
    }
    return c;
}

namespace detail {
// A generated view has exactly one column per member, in declaration order.
// World access and query temporaries must use the same field mapping.
template <bool Store, class T, class View>
inline void transfer_row(T &value, const View &view, std::uint32_t row) noexcept {
    constexpr auto fields = std::define_static_array(fields_of(^^std::remove_const_t<T>));
    constexpr auto columns = std::define_static_array(fields_of(^^View));
    static_assert(fields.size() == columns.size());
    template for (constexpr auto i : std::views::iota(0uz, fields.size())) {
        if constexpr (Store) view.[:columns[i]:][row] = value.[:fields[i]:];
        else value.[:fields[i]:] = view.[:columns[i]:][row];
    }
}
}

// Byte address of field `f` of the component at row `i` of a chunk with `rows` rows, for code that
// copies components field by field at run time (row moves, get/set).
inline std::size_t field_address(const component_info &ci, std::uint32_t f, std::uint32_t i,
                                 std::uint32_t rows) noexcept {
    return match (ci.kind) -> std::size_t {
        case layout::soa => std::size_t{ci.fields[f].prefix} * rows + std::size_t{i} * ci.fields[f].size;
        case layout::aos => std::size_t{i} * ci.size + ci.fields[f].offset;
        case layout::aosoa => std::size_t{i / aosoa_block} * aosoa_block * ci.size +
               std::size_t{ci.fields[f].prefix} * aosoa_block + std::size_t{i % aosoa_block} * ci.fields[f].size;
        case layout::split => ci.fields[f].cold
               ? std::size_t{ci.hot_size} * rows + std::size_t{ci.fields[f].prefix} * rows + std::size_t{i} * ci.fields[f].size
               : std::size_t{i} * ci.hot_size + ci.fields[f].prefix;
    };
}
}
