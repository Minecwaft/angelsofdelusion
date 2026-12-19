module;
#include <immintrin.h>
export module reisa:query;
import std;
import hoshino;
import :core;
import :meta;
import :table;
import :change;

export namespace reisa {
template <class T> struct read {};
template <class T> struct write {};
template <class T> struct with {};
template <class T> struct without {};
template <class Term> struct optional {};
template <class R, class T> struct up {};

namespace detail {
enum class term_kind : std::uint8_t { read, write, with, without, optional_read, optional_write, changed, added, up };

template <class Term> struct term_traits;
template <class T> struct term_traits<read<T>> {
    using component = T;
    static constexpr term_kind kind = term_kind::read;
};
template <class T> struct term_traits<write<T>> {
    using component = T;
    static constexpr term_kind kind = term_kind::write;
};
template <class T> struct term_traits<with<T>> {
    using component = T;
    static constexpr term_kind kind = term_kind::with;
};
template <class T> struct term_traits<without<T>> {
    using component = T;
    static constexpr term_kind kind = term_kind::without;
};
template <class T> struct term_traits<optional<read<T>>> {
    using component = T;
    static constexpr term_kind kind = term_kind::optional_read;
};
template <class T> struct term_traits<optional<write<T>>> {
    using component = T;
    static constexpr term_kind kind = term_kind::optional_write;
};
template <class T> struct term_traits<changed<T>> {
    using component = T;
    static constexpr term_kind kind = term_kind::changed;
};
template <class T> struct term_traits<added<T>> {
    using component = T;
    static constexpr term_kind kind = term_kind::added;
};
template <class R, class T> struct term_traits<up<R, T>> {
    using component = T;
    using relation = R;
    static constexpr term_kind kind = term_kind::up;
};

template <class Term> using term_component = typename term_traits<Term>::component;
template <class Term> inline constexpr term_kind kind_of = term_traits<Term>::kind;
template <class Term>
inline constexpr bool is_data_term = kind_of<Term> == term_kind::read || kind_of<Term> == term_kind::write ||
                                     kind_of<Term> == term_kind::optional_read ||
                                     kind_of<Term> == term_kind::optional_write;
template <class Term>
inline constexpr bool is_optional_term =
    kind_of<Term> == term_kind::optional_read || kind_of<Term> == term_kind::optional_write;
template <class Term>
inline constexpr bool is_const_term = kind_of<Term> == term_kind::read || kind_of<Term> == term_kind::optional_read;
template <class Term>
inline constexpr bool is_change_term = kind_of<Term> == term_kind::changed || kind_of<Term> == term_kind::added;
template <class Term>
inline constexpr bool is_write_term = kind_of<Term> == term_kind::write || kind_of<Term> == term_kind::optional_write;
}

// The each() parameter type of a term: read -> const T &, write -> T &, optional -> pointer.
template <class Term> struct term_param;
template <class T> struct term_param<read<T>> {
    using type = const T &;
};
template <class T> struct term_param<write<T>> {
    using type = T &;
};
template <class T> struct term_param<optional<read<T>>> {
    using type = const T *;
};
template <class T> struct term_param<optional<write<T>>> {
    using type = T *;
};
template <class R, class T> struct term_param<up<R, T>> { using type = const T *; };
template <class Term> using term_param_t = typename term_param<Term>::type;

namespace detail {
consteval bool is_punct(std::meta::token t, std::meta::punctuator p) {
    return std::meta::token_kind_of(t) == std::meta::token_kind::punctuator && std::meta::punctuator_of(t) == p;
}
}

template <class W>
__macro each(W &&world, std::meta::token_sequence terms, std::meta::token_sequence body) {
    using namespace std::meta;
    using detail::is_punct;
    token_sequence inner = terms;
    if (inner.size() >= 2 && is_punct(inner.front(), punctuator::left_paren) && is_punct(inner.back(), punctuator::right_paren))
        inner = inner.subseq(1, inner.size() - 2);
    if (inner.empty())
        throw "reisa::each!: the term list is empty";
    std::vector<token_sequence> term_list, params;
    std::size_t start = 0;
    int depth = 0;
    auto flush = [&](std::size_t end) {
        if (end == start)
            throw "reisa::each!: empty term in the term list";
        const token_sequence g = inner.subseq(start, end - start);
        // "term-type name": the name is a trailing identifier after the closing '>' of the type.
        const bool named = g.size() > 1 && token_kind_of(g.back()) == token_kind::identifier &&
                           (is_punct(g[g.size() - 2], punctuator::greater) ||
                            is_punct(g[g.size() - 2], punctuator::greater_greater));
        const token_sequence term = named ? g.subseq(0, g.size() - 1) : g;
        term_list.push_back(term);
        if (named) {
            const token_sequence name = g.subseq(g.size() - 1, 1);
            params.push_back(^^{ ::reisa::term_param_t<$term> $name });
        }
    };
    for (std::size_t i = 0; i < inner.size(); ++i) {
        const token t = inner[i];
        if (token_kind_of(t) != token_kind::punctuator)
            continue;
        const punctuator p = punctuator_of(t);
        if (p == punctuator::less || p == punctuator::left_paren)
            ++depth;
        else if (p == punctuator::greater || p == punctuator::right_paren)
            --depth;
        else if (p == punctuator::greater_greater)
            depth -= 2;
        else if (p == punctuator::comma && depth == 0) {
            flush(i);
            start = i + 1;
        }
    }
    flush(inner.size());
    return ^^{ ($world).template query<${term_list...}>().each([&](${params...}) $body) };
}

class query_cache_set {
public:
    static constexpr std::uint32_t none = ~0u;

    // The cache key. changed/added only distinguish slots (each slot records its last run tick).
    struct masks {
        component_mask required;
        component_mask excluded;
        component_mask changed;
        component_mask added;
        inline constexpr bool operator==(const masks &) const noexcept = default;
    };

    query_cache_set() = default;
    query_cache_set(query_cache_set &&) noexcept = default;
    query_cache_set &operator=(query_cache_set &&) noexcept = default;

    inline static result<query_cache_set> open(std::uint32_t max_queries, std::uint32_t max_tables) noexcept {
        if (max_queries == 0 || max_tables == 0)
            return std::unexpected(error::invalid_argument);
        query_cache_set q;
        q.max_queries_ = max_queries;
        q.max_tables_ = max_tables;
        q.masks_ = slab<masks>::open(max_queries, 3)??;
        q.progress_ = slab<std::uint32_t>::open(std::size_t{max_queries} * progress_words, 4)??;
        q.lists_ = slab<std::uint32_t>::open(std::size_t{max_queries} * max_tables, 5)??;
        // Query registration can run inside a hot system. Commit the fixed
        // match lists here so a first use cannot request OS pages in the tick.
        q.masks_.ensure(max_queries)??;
        q.progress_.ensure(std::size_t{max_queries}*progress_words)??;
        q.lists_.ensure(std::size_t{max_queries}*max_tables)??;
        if (auto map = decltype(q.by_masks_)::open(max_queries)) q.by_masks_ = std::move(*map);
        else return std::unexpected(error::reserve_failed);
        return q;
    }

    // The slot for `m`, created on first use; `none` when the set is full.
    inline std::uint32_t slot(const masks &m) noexcept {
        if (const std::uint32_t *s = by_masks_.find(m))
            return *s;
        if (used_ == max_queries_)
            return none;
        const std::uint32_t s = used_;
        masks_[s] = m;
        progress_[progress_words * s] = 0;     // tables examined
        progress_[progress_words * s + 1] = 0; // tables matched
        progress_[progress_words * s + 2] = 0; // change tick of the last run
        if (!by_masks_.insert(m, s))
            return none;
        ++used_;
        return s;
    }

    // The matching tables of `s`, after appending every table created since the last call.
    inline std::span<const std::uint32_t> refresh(std::uint32_t s, const table_store &tables) noexcept {
        std::uint32_t &seen = progress_[progress_words * s];
        std::uint32_t &count = progress_[progress_words * s + 1];
        const masks &m = masks_[s];
        std::uint32_t *list = lists_.data() + std::size_t{s} * max_tables_;
        for (; seen < tables.table_count(); ++seen)
            if (matches(tables.mask(seen), m))
                list[count++] = seen;
        return {list, count};
    }

    inline std::uint32_t size() const noexcept { return used_; }
    inline const masks &masks_of(std::uint32_t s) const noexcept { return masks_[s]; }
    inline std::uint32_t capacity() const noexcept { return max_queries_; }

    // The change tick of slot s's last run (0 before the first).
    inline auto &last_run(this auto &self, std::uint32_t s) noexcept { return self.progress_[progress_words * s + 2]; }

    // The only observable ordering is stamp > cursor.
    inline change_tick rebase(table_store &tables) noexcept {
        for (std::uint32_t s = 0; s < used_; ++s) {
            lists_[s] = last_run(s);
            progress_[progress_words * s] = progress_[progress_words * s + 1] = 0;
        }
        const auto rank = [&](change_tick stamp) noexcept {
            if (!stamp) return 0u;
            change_tick r = 1;
            for (std::uint32_t s = 0; s < used_; ++s) r += lists_[s] < stamp;
            return r;
        };
        tables.rebase_ticks(rank);
        for (std::uint32_t s = 0; s < used_; ++s) last_run(s) = rank(lists_[s]);
        return used_ + 2;
    }

    // Query registration order can differ between a fresh scratch world and
    // the source. Restore progress by filter identity, never by transient slot.
    template <class V> inline void visit_state(this auto &self, V &v, change_tick now) {
        std::uint32_t saved = 0;
        if constexpr (!V::restoring)
            for (std::uint32_t s = 0; s < self.used_; ++s) saved += self.last_run(s) != 0;
        v.local(saved);
        if constexpr (V::restoring) {
            if (saved > self.max_queries_ || v.failed) return v.fail();
            for (std::uint32_t s = 0; s < self.used_; ++s) {
                self.progress_[progress_words * s] = self.progress_[progress_words * s + 1] = 0;
                self.last_run(s) = 0;
            }
            for (std::uint32_t i = 0; i < saved; ++i) {
                masks key{};
                change_tick cursor{};
                v.local(key);
                v.local(cursor);
                if (v.failed || !cursor || cursor > now || key.required.intersects(key.excluded) ||
                    !key.required.covers(key.changed) || !key.required.covers(key.added) ||
                    (key.changed == component_mask{} && key.added == component_mask{})) return v.fail();
                const auto s = self.slot(key);
                if (s == none || self.last_run(s)) return v.fail();
                self.last_run(s) = cursor;
            }
        } else {
            for (std::uint32_t s = 0; s < self.used_; ++s)
                if (self.last_run(s)) {
                    v.local(self.masks_[s]);
                    v.local(self.last_run(s));
                }
        }
    }

    static inline bool matches(const component_mask &table, const masks &m) noexcept {
        return table.covers(m.required) && !table.intersects(m.excluded);
    }

private:
    static constexpr std::size_t progress_words = 3;

    hoshino::bounded_map<masks, std::uint32_t> by_masks_;
    slab<masks> masks_;
    slab<std::uint32_t> progress_;
    slab<std::uint32_t> lists_;
    std::uint32_t max_queries_ = 0;
    std::uint32_t max_tables_ = 0;
    std::uint32_t used_ = 0;
};

// Reserve one workspace per concurrently active masked iteration at startup.
// An inner query must use a distinct workspace while the outer span is live.
class alignas(64) mask_scratch {
    template<class, class...> friend class query;
    std::array<std::uint64_t, 1024> bits;
    std::array<std::uint8_t, 65536> pass;
    mask_scratch() noexcept {}
public:
    mask_scratch(const mask_scratch&) = delete;
    static result<std::unique_ptr<mask_scratch>> open() noexcept {
        std::unique_ptr<mask_scratch> p(new (std::nothrow) mask_scratch);
        if (!p) return std::unexpected(error::reserve_failed);
        return p;
    }
};
static_assert(sizeof(mask_scratch)==72*1024 && alignof(mask_scratch)==64);

// A query over world W. Cheap to make and to copy: it holds the world and a cache slot. It is a
// transient view and must not outlive the world.
template <class W, class... Terms> class query {
    template <class Term> using C = detail::term_component<Term>;

    static consteval void validate() {
        std::vector<std::meta::info> seen;
        (
            [&] {
                const std::meta::info c = ^^C<Terms>;
                const auto storage = W::template info_of<C<Terms>>.storage;
                if (storage == backend_kind::singleton || storage == backend_kind::event || storage == backend_kind::relation)
                    detail::reject("reisa: resources and events are not entity-keyed; use world::resource<T>() or "
                                   "world::events<T>()",
                                   c);
                if constexpr (detail::is_data_term<Terms> && W::template info_of<C<Terms>>.empty)
                    detail::reject("reisa: empty tags require with<T> or without<T>", c);
                if constexpr (detail::kind_of<Terms> == detail::term_kind::up) {
                    using R = typename detail::term_traits<Terms>::relation;
                    if (!W::template is_hierarchy<R>)
                        detail::reject("reisa: up<R, T> needs R to be an exclusive [[=reisa::relation{}]]", ^^R);
                    if (!W::template entity_component<C<Terms>> || W::template info_of<C<Terms>>.empty)
                        detail::reject("reisa: up<R, T> needs an entity-keyed data component T", c);
                    return; // may accompany a data term on T
                }
                if constexpr (detail::is_change_term<Terms>) {
                    // changed<T>/added<T> may accompany a data term on T; ticks exist on tables only.
                    if (!W::template info_of<C<Terms>>.track_changes)
                        detail::reject("reisa: changed<T> and added<T> need T annotated [[=reisa::track_changes{}]]", c);
                    return;
                }
                for (std::meta::info s : seen)
                    if (s == c)
                        detail::reject("reisa: a component appears in more than one term of a query", c);
                seen.push_back(c);
            }(),
            ...);
    }
    static_assert((validate(), true));

    template <class Term> static constexpr bool in_table = W::template in_table<C<Term>>;
    // A filter that is decided per row (a with/without on a non-table backend).
    template <class Term>
    static constexpr bool row_filter =
        !in_table<Term> && (detail::kind_of<Term> == detail::term_kind::with ||
                            detail::kind_of<Term> == detail::term_kind::without);
    static constexpr bool has_row_filters = (row_filter<Terms> || ...);
    // A row filter on a bitset tag (filter_bits tests these 8 rows at a time with a gather).
    template <class Term>
    static constexpr bool tag_filter = row_filter<Term> && W::template info_of<C<Term>>.storage == backend_kind::tag;
    static constexpr bool tag_filters_only = has_row_filters && ((!row_filter<Terms> || tag_filter<Terms>) && ...);
    // changed<T> on a track_rows component: also a per-row test against T's row ticks.
    template <class Term>
    static constexpr bool row_tick_term =
        detail::kind_of<Term> == detail::term_kind::changed && W::template info_of<C<Term>>.track_rows;
    static constexpr bool has_row_ticks = (row_tick_term<Terms> || ...);
    // write<T> on a track_rows component: visited rows get their tick stamped.
    template <class Term>
    static constexpr bool row_stamp_term =
        detail::is_write_term<Term> && in_table<Term> && W::template info_of<C<Term>>.track_rows;
    static constexpr bool has_row_stamps = (row_stamp_term<Terms> || ...);
    // Whether rows of a visited chunk are tested one by one (entity filters or row ticks).
    static constexpr bool has_row_masks = has_row_filters || has_row_ticks;
    static constexpr bool has_change_terms = (detail::is_change_term<Terms> || ...);

public:
    static constexpr query_cache_set::masks table_masks = [] {
        query_cache_set::masks m;
        (
            [&] {
                if constexpr (in_table<Terms>) {
                    constexpr auto k = detail::kind_of<Terms>;
                    constexpr std::uint32_t id = W::template id_of<C<Terms>>();
                    if constexpr (k == detail::term_kind::read || k == detail::term_kind::write ||
                                  k == detail::term_kind::with)
                        m.required.set(id);
                    else if constexpr (k == detail::term_kind::without)
                        m.excluded.set(id);
                    else if constexpr (k == detail::term_kind::changed)
                        m.required.set(id), m.changed.set(id);
                    else if constexpr (k == detail::term_kind::added)
                        m.required.set(id), m.added.set(id);
                }
            }(),
            ...);
        return m;
    }();

    inline query(W &w, std::uint32_t slot) noexcept : w_(&w), slot_(slot) {}
    // The same as w.query<Terms...>() (for generic callers such as :schedule).
    static inline query make(W &w) noexcept { return w.template query<Terms...>(); }
    // Brings the cached table list up to date. The schedule calls it serially before a wave, so
    // the refreshes inside the wave's concurrent runs find nothing new and write nothing.
    inline void prepare() noexcept {
        if (slot_ != query_cache_set::none)
            (void)w_->queries_.refresh(slot_, w_->tables_);
    }

    template <class Fn> [[=hoshino::hot]] inline void each_chunk(Fn &&fn) {
        static_assert(((detail::kind_of<Terms> != detail::term_kind::up) && ...),
                      "reisa: up<R, T> is a per-entity term; use each(), at() or each_of()");
        static_assert(((!detail::is_data_term<Terms> || in_table<Terms>) && ...),
                      "reisa: each_chunk reads table components only; use each() for other backends");
        const change_tick since = begin_run();
        for_tables([&](std::uint32_t t) {
            const table_header &h = w_->tables_.header(t);
            const term_offsets offsets = offsets_of(t);
            for (std::uint32_t c = 0; c < h.chunk_count && (c << h.shift) < h.rows; ++c)
                run_chunk(t, c, since, offsets, fn);
        });
        end_run(since);
    }

    template <class Fn> inline void each_chunk_masked(mask_scratch &scratch, Fn &&fn) {
        static_assert(((detail::kind_of<Terms> != detail::term_kind::up) && ...),
                      "reisa: up<R, T> is a per-entity term; use each(), at() or each_of()");
        static_assert(((!detail::is_data_term<Terms> || in_table<Terms>) && ...),
                      "reisa: each_chunk_masked reads table components only; use each() for other backends");
        static_assert(!((detail::is_data_term<Terms> && W::template info_of<C<Terms>>.kind == layout::aosoa) || ...),
                      "reisa: each_chunk_masked takes no aosoa terms");
        const change_tick since = begin_run();
        const table_store &tables = w_->tables_;
        for_tables([&](std::uint32_t t) {
            const table_header &h = tables.header(t);
            const term_offsets offsets = offsets_of(t);
            const std::uint32_t per_chunk = 1u << h.shift;
            for (std::uint32_t c = 0; c < h.chunk_count && (c << h.shift) < h.rows; ++c) {
                if constexpr (has_change_terms)
                    if (!chunk_changed(t, c, since))
                        continue;
                stamp_writes(t, c);
                const std::uint32_t n = std::min(per_chunk, h.rows - (c << h.shift));
                auto& bits = scratch.bits;
                const std::uint32_t words = row_bits(t, c, n, since, bits.data());
                if constexpr (has_row_stamps) // the body may write passing rows only
                    for (std::uint32_t w = 0; w < words; ++w)
                        stamp_row_mask(t, c, w * 64, bits[w]);
                // Bits to bytes, 64 rows per vpmovm2b (+ and 1, so a passing row reads 1).
                auto& pass = scratch.pass;
                for (std::uint32_t w = 0; w < words; ++w)
                    _mm512_store_si512(pass.data() + std::size_t{w} * 64,
                                       _mm512_and_si512(_mm512_movm_epi8(static_cast<__mmask64>(bits[w])), _mm512_set1_epi8(1)));
                std::byte *base = tables.chunk(t, c);
                const auto &[...column_offset] = offsets;
                auto [...views] = std::tuple_cat(chunk_arg<Terms>(base, column_offset, per_chunk, 0)...);
                fn(auto(views)..., std::size_t{n}, std::span<const std::uint8_t>(pass.data(), n));
            }
        });
        end_run(since);
    }

    template <std::uint32_t J, class Fn> inline void par_each_chunk(hoshino::basic_executor<J> &ex, Fn &&fn) {
        parallel_chunks(ex,nullptr,fn);
    }
    // Logical lanes own disjoint buffers. Order by absolute chunk ordinal so
    // the merged spawn order cannot depend on the executor's claim order.
    template <std::uint32_t J,class Commands,class Fn>
    inline void par_each_chunk(hoshino::basic_executor<J>& ex,Commands& cmds,Fn&& fn)
        pre(cmds.workers()>=ex.concurrency()) {
        parallel_chunks(ex,&cmds,fn);
    }
    template <std::uint32_t J,class Commands,class Fn>
    inline void parallel_chunks(hoshino::basic_executor<J>& ex,Commands cmds,Fn& fn) {
        constexpr bool recording=!std::is_same_v<Commands,std::nullptr_t>;
        static_assert(((detail::kind_of<Terms> != detail::term_kind::up) && ...),
                      "reisa: up<R, T> is a per-entity term; use each(), at() or each_of()");
        static_assert(((!detail::is_data_term<Terms> || in_table<Terms>) && ...),
                      "reisa: par_each_chunk reads table components only");
        if (slot_ == query_cache_set::none) {
            if constexpr(recording) each_chunk([&](auto&&... x) requires requires { fn(cmds->buffer(0),x...); } { fn(cmds->buffer(0),x...); });
            else each_chunk(fn);
            return;
        }
        const change_tick since = begin_run();
        const table_store &tables = w_->tables_;
        const std::span<const std::uint32_t> list = w_->queries_.refresh(slot_, tables);
        std::uint32_t total = 0;
        for (std::uint32_t t : list)
            total += chunks_in(t);
        const std::uint32_t parts = std::min(total, ex.concurrency() * (recording ? 1 : 8));
        ex.parallel_for(parts, [&](std::uint32_t k) {
            const std::uint32_t lo = static_cast<std::uint32_t>(std::uint64_t{total} * k / parts);
            const std::uint32_t hi = static_cast<std::uint32_t>(std::uint64_t{total} * (k + 1) / parts);
            std::uint32_t first = 0; // ordinal of the current table's chunk 0
            for (std::uint32_t t : list) {
                const std::uint32_t n = chunks_in(t);
                const std::uint32_t a = std::max(lo, first), b = std::min(hi, first + n);
                if (a < b) {
                    const term_offsets offsets = offsets_of(t);
                    for (std::uint32_t o = a; o < b; ++o)
                        if constexpr(recording) {
                            auto& buf=cmds->buffer(k);
                            buf.begin_chunk(o);
                            auto emit=[&](auto&&... x) requires requires { fn(buf,x...); } { fn(buf,x...); };
                            run_chunk(t,o-first,since,offsets,emit);
                        } else run_chunk(t, o - first, since, offsets, fn);
                }
                first += n;
                if (first >= hi)
                    break;
            }
        });
        end_run(since);
    }

    // The query over the sources of `target` under the non-exclusive relation R: each_of
    // over w.sources<R>(target), so fn takes each()'s arguments; returns how many ran.
    template <class R, class Fn> inline std::uint32_t with_target(entity target, Fn &&fn) {
        return each_of(w_->template sources<R>(target), std::forward<Fn>(fn));
    }

    template <class Fn> [[=hoshino::hot]] inline void each(Fn &&fn) {
        const table_store &tables = w_->tables_;
        const change_tick since = begin_run();
        for_tables([&](std::uint32_t t) {
            const table_header &h = tables.header(t);
            const std::uint32_t per_chunk = 1u << h.shift;
            const std::array<std::uint32_t, sizeof...(Terms)> offsets{offset_of<Terms>(t)...};
            for (std::uint32_t c = 0; c < h.chunk_count; ++c) {
                const std::uint32_t first_row = c << h.shift;
                if (first_row >= h.rows)
                    break;
                if constexpr (has_change_terms)
                    if (!chunk_changed(t, c, since))
                        continue;
                stamp_writes(t, c);
                const std::uint32_t n = std::min(per_chunk, h.rows - first_row);
                std::byte *base = tables.chunk(t, c);
                const entity *ents = tables.entities(t, c);
                for (std::uint32_t i = 0; i < n; ++i) {
                    const entity e = ents[i];
                    if constexpr (has_row_filters)
                        if (!passes(e))
                            continue;
                    if constexpr (has_row_ticks)
                        if (!row_ticks_pass(t, c, i, since))
                            continue;
                    if (!keyed_present(e))
                        continue;
                    if constexpr (has_row_stamps)
                        stamp_rows(t, c, i, 1);
                    invoke_row(fn, e, base, offsets, per_chunk, i);
                }
            }
        });
        end_run(since);
    }

    template <class Fn> inline result<void> at(entity e, Fn &&fn) {
        static_assert(!has_change_terms, "reisa: at() and each_of() take no changed/added terms");
        const auto *rec = w_->record(e);
        if (!rec)
            return std::unexpected(error::entity_dead);
        if (!visit(e, rec->at, fn))
            return std::unexpected(error::component_missing);
        return {};
    }

    template <class Fn> inline std::uint32_t each_of(std::span<const entity> handles, Fn &&fn) {
        static_assert(!has_change_terms, "reisa: at() and each_of() take no changed/added terms");
        constexpr std::size_t record_lead = 16, row_lead = 8;
        const std::size_t n = handles.size();
        const entity *hs = handles.data();
        std::uint32_t ran = 0;
        for (std::size_t k = 0; k < n; ++k) {
            if (k + record_lead < n) {
                const std::uint32_t i = hs[k + record_lead].index();
                if (i < w_->where_extent_)
                    detail::prefetch_line<0>(w_->where_.data() + i);
            }
            if (k + row_lead < n)
                if (const auto *r = w_->record(hs[k + row_lead]))
                    prefetch_row(r->at);
            if (const auto *rec = w_->record(hs[k]))
                ran += visit(hs[k], rec->at, fn) ? 1u : 0u;
        }
        return ran;
    }

    // Matching entities. A query with change terms consumes the changes it counts.
    inline std::uint32_t count() {
        std::uint32_t n = 0;
        each([&](entity, auto &&...) { ++n; });
        return n;
    }

    // Whether e is alive and matches every term.
    inline bool contains(entity e) const noexcept {
        const auto *rec = w_->record(e);
        if (!rec)
            return false;
        const location at = rec->at;
        return query_cache_set::matches(w_->tables_.mask(at.table), current_masks()) && passes(e) && keyed_present(e);
    }

    inline result<query> with_id(component_id id) const noexcept { return restricted(id, true); }
    inline result<query> without_id(component_id id) const noexcept { return restricted(id, false); }

private:
    inline const query_cache_set::masks &current_masks() const noexcept {
        return slot_ != query_cache_set::none ? w_->queries_.masks_of(slot_) : table_masks;
    }
    inline result<query> restricted(component_id id, bool required) const noexcept {
        if (id.value >= w_->tables_.component_total() || w_->tables_.component(id.value).storage != backend_kind::table ||
            (id.value >= W::component_count && !w_->dynamic().defined(id)))
            return std::unexpected(error::invalid_argument);
        query_cache_set::masks m = current_masks();
        (required ? m.required : m.excluded).set(id.value);
        const std::uint32_t s = w_->queries_.slot(m);
        if (s == query_cache_set::none)
            return std::unexpected(error::capacity_exhausted);
        return query(*w_, s);
    }

    // at()'s body: e (alive, at `loc`) through fn if it matches.
    template <class Fn> inline bool visit(entity e, location loc, Fn &fn) {
        const table_store &tables = w_->tables_;
        const component_mask &m = tables.mask(loc.table);
        const query_cache_set::masks &q = current_masks();
        if (!m.covers(q.required) || m.intersects(q.excluded))
            return false;
        if constexpr (has_row_filters)
            if (!passes(e))
                return false;
        if (!keyed_present(e))
            return false;
        const table_header &h = tables.header(loc.table);
        const std::uint32_t c = loc.row >> h.shift;
        const std::uint32_t i = loc.row & ((1u << h.shift) - 1);
        stamp_writes(loc.table, c);
        if constexpr (has_row_stamps)
            stamp_rows(loc.table, c, i, 1);
        std::byte *base = tables.chunk(loc.table, c);
        invoke_row(fn, e, base, offsets_of(loc.table), 1u << h.shift, i);
        return true;
    }
    // Requests the first line of each table data term's value at `loc` (each_of's pipeline).
    inline void prefetch_row(location loc) const noexcept {
        const table_store &tables = w_->tables_;
        const table_header &h = tables.header(loc.table);
        const std::byte *base = tables.chunk(loc.table, loc.row >> h.shift);
        const std::uint32_t i = loc.row & ((1u << h.shift) - 1);
        (prefetch_term<Terms>(loc.table, base, i, 1u << h.shift), ...);
    }
    template <class Term>
    inline void prefetch_term(std::uint32_t t, const std::byte *base, std::uint32_t i, std::uint32_t rows) const noexcept {
        if constexpr (detail::is_data_term<Term> && in_table<Term> && !W::template info_of<C<Term>>.empty) {
            const std::uint32_t off = offset_of<Term>(t);
            if (off == table_store::absent)
                return;
            using T = C<Term>;
            constexpr layout L = W::template info_of<T>.kind;
            if constexpr (L == layout::aos) {
                detail::prefetch_line<detail::is_const_term<Term> ? 0 : 1>(base + off + std::size_t{i} * sizeof(T));
            } else {
                // Split layouts: one line per field column (soa) or per 16-row block (aosoa).
                const auto view = make_columns<T, L, true>(const_cast<std::byte *>(base) + off, rows);
                template for (constexpr auto col : detail::fields_of(^^columns_t<T, L, true>))
                    detail::prefetch_line<detail::is_const_term<Term> ? 0 : 1>(&view.[:col:][i]);
            }
        }
    }

    inline std::uint32_t chunks_in(std::uint32_t t) const noexcept {
        const table_header &h = w_->tables_.header(t);
        return (h.rows + (1u << h.shift) - 1) >> h.shift;
    }

    // The term offsets of table t, computed once per table rather than once per chunk.
    using term_offsets = std::array<std::uint32_t, sizeof...(Terms)>;
    inline term_offsets offsets_of(std::uint32_t t) const noexcept { return {offset_of<Terms>(t)...}; }

    // Both scans and handle lookups must scatter split-layout writes after the callback.
    template <class Fn>
    inline void invoke_row(Fn &fn, entity e, std::byte *base, const term_offsets &offsets,
                           std::uint32_t per_chunk, std::uint32_t i) {
        const auto &[...column_offset] = offsets;
        auto [...holders] = std::tuple_cat(entity_arg<Terms>(e, base, column_offset, per_chunk, i)...);
        if constexpr (std::invocable<Fn &, entity, decltype(holders.get())...>)
            fn(e, holders.get()...);
        else
            fn(holders.get()...);
        (holders.commit(), ...);
    }

    // One chunk of each_chunk: fn per run of passing rows (see each_chunk).
    template <class Fn>
    inline void run_chunk(std::uint32_t t, std::uint32_t c, change_tick since, const term_offsets &offsets, Fn &fn) {
        constexpr bool blocked = ((detail::is_data_term<Terms> && W::template info_of<C<Terms>>.kind == layout::aosoa) || ...);
        const table_store &tables = w_->tables_;
        const table_header &h = tables.header(t);
        if constexpr (has_change_terms)
            if (!chunk_changed(t, c, since))
                return;
        stamp_writes(t, c);
        const std::uint32_t per_chunk = 1u << h.shift;
        const std::uint32_t first_row = c << h.shift;
        const std::uint32_t n = std::min(per_chunk, h.rows - first_row);
        std::byte *base = tables.chunk(t, c);
        auto run = [&](std::uint32_t first, std::uint32_t count) {
            const auto &[...column_offset] = offsets;
            auto [...views] = std::tuple_cat(chunk_arg<Terms>(base, column_offset, per_chunk, first)...);
            if constexpr (std::invocable<Fn &, const entity *, decltype(auto(views))..., std::size_t>)
                fn(static_cast<const entity *>(tables.entities(t, c) + first), auto(views)..., std::size_t{count});
            else
                fn(auto(views)..., std::size_t{count});
            if constexpr (has_row_stamps)
                stamp_rows(t, c, first, count);
        };
        if constexpr (!has_row_masks) {
            if constexpr (blocked) {
                for (std::uint32_t f = 0; f < n; f += aosoa_block)
                    run(f, std::min<std::uint32_t>(aosoa_block, n - f));
            } else {
                run(0, n);
            }
        } else {
            std::array<std::uint64_t, max_chunk_words> bits;
            const std::uint32_t words = row_bits(t, c, n, since, bits.data());
            std::uint32_t pending = 0, length = 0; // a run that may continue into the next word
            for (std::uint32_t w = 0; w < words; ++w) {
                std::uint64_t m = bits[w];
                std::uint32_t at = 0;
                while (at < 64) {
                    const std::uint64_t rest = at == 0 ? m : m >> at;
                    if (rest == 0)
                        break;
                    const std::uint32_t start = at + static_cast<std::uint32_t>(std::countr_zero(rest));
                    const std::uint32_t ones = static_cast<std::uint32_t>(std::countr_one(m >> start));
                    const std::uint32_t first = w * 64 + start;
                    if (length != 0 && pending + length == first) {
                        length += ones; // continues the run carried from the previous word
                    } else {
                        if (length != 0)
                            emit_run<blocked>(pending, length, run);
                        pending = first;
                        length = ones;
                    }
                    at = start + ones;
                    if (at < 64) { // the run ends inside this word
                        emit_run<blocked>(pending, length, run);
                        length = 0;
                    }
                }
            }
            if (length != 0)
                emit_run<blocked>(pending, length, run);
        }
    }

    // A chunk holds at most 2^16 rows (create_table caps the shift at 16).
    static constexpr std::uint32_t max_chunk_words = (1u << 16) / 64;

    // Rows [first, first + count) through run, split at 16-row block edges when a term is aosoa.
    template <bool Blocked, class Run> static inline void emit_run(std::uint32_t first, std::uint32_t count, Run &run) {
        if constexpr (Blocked) {
            while (count != 0) {
                const std::uint32_t room = aosoa_block - first % aosoa_block;
                const std::uint32_t k = std::min(room, count);
                run(first, k);
                first += k;
                count -= k;
            }
        } else {
            run(first, count);
        }
    }

    inline std::uint32_t row_bits(std::uint32_t t, std::uint32_t c, std::uint32_t n, change_tick since,
                                  std::uint64_t *bits) const noexcept {
        std::uint32_t words = (n + 63) / 64;
        if constexpr (has_row_filters) {
            words = filter_bits(w_->tables_.entities(t, c), n, bits);
        } else {
            for (std::uint32_t w = 0; w < words; ++w)
                bits[w] = w + 1 < words || n % 64 == 0 ? ~std::uint64_t{0} : (std::uint64_t{1} << (n % 64)) - 1;
        }
        if constexpr (has_row_ticks)
            (and_row_ticks<Terms>(t, c, words, since, bits), ...);
        return words;
    }
    template <class Term>
    inline void and_row_ticks(std::uint32_t t, std::uint32_t c, std::uint32_t words, change_tick since,
                              std::uint64_t *bits) const noexcept {
        if constexpr (row_tick_term<Term>) {
            // Loads are masked by the bits so far: only rows below n (inside the column, which may
            // be shorter than 64 rows) are read.
            const std::uint32_t *ticks = w_->tables_.row_ticks(t, c, W::template id_of<C<Term>>());
            using V = std::simd::vec<std::uint32_t, 16>;
            for (std::uint32_t w = 0; w < words; ++w) {
                std::uint64_t m = 0;
                for (unsigned shift = 0; shift < 64; shift += 16) {
                    const auto k = std::uint16_t(bits[w] >> shift);
                    if (!k) continue;
                    const V::mask_type active{std::bitset<16>(k)};
                    const auto rows = std::simd::partial_load<V>(ticks + w*64 + shift, 16, active);
                    m |= ((rows > since) & active).to_bitset().to_ullong() << shift;
                }
                bits[w] = m;
            }
        }
    }
    // each()'s per-row form of and_row_ticks.
    inline bool row_ticks_pass(std::uint32_t t, std::uint32_t c, std::uint32_t i, change_tick since) const noexcept {
        return ((!row_tick_term<Terms> || w_->tables_.row_ticks(t, c, W::template id_of<C<Terms>>())[i] > since) && ...);
    }
    // Only optional writes can lack their column in a matching archetype.
    template <bool Rows, class Stamp>
    inline void for_tracked_writes(std::uint32_t t, Stamp stamp) const noexcept {
        ([&] {
            if constexpr (Rows ? row_stamp_term<Terms> :
                          detail::is_write_term<Terms> && in_table<Terms> && W::template info_of<C<Terms>>.track_changes) {
                constexpr auto id = W::template id_of<C<Terms>>();
                if constexpr (detail::is_optional_term<Terms>)
                    if (!w_->tables_.mask(t).test(id))
                        return;
                stamp(id);
            }
        }(), ...);
    }
    // Stamps rows [first, first + count) of chunk c with the world tick in every track_rows write
    // term's column (the visited rows; whether or not the body writes them, like stamp_writes).
    inline void stamp_rows(std::uint32_t t, std::uint32_t c, std::uint32_t first, std::uint32_t count) const noexcept {
        for_tracked_writes<true>(t, [&](auto id) { std::fill_n(w_->tables_.row_ticks(t, c, id) + first, count, w_->tick_); });
    }
    // Stamps the rows of chunk c whose bit is set in `mask` (rows base .. base + 63).
    inline void stamp_row_mask(std::uint32_t t, std::uint32_t c, std::uint32_t base, std::uint64_t mask) const noexcept {
        for_tracked_writes<true>(t, [&](auto id) {
            std::uint32_t *ticks = w_->tables_.row_ticks(t, c, id) + base;
            using V = std::simd::vec<std::uint32_t, 16>;
            for (; mask; mask >>= 16, ticks += 16)
                std::simd::partial_store(V(w_->tick_), ticks, 16, V::mask_type{std::bitset<16>(mask)});
        });
    }
    inline std::uint32_t filter_bits(const entity *ents, std::uint32_t n, std::uint64_t *bits) const noexcept {
        const std::uint32_t words = (n + 63) / 64;
        if constexpr (tag_filters_only) {
            const __m512i low32 = _mm512_set1_epi64(0xFFFFFFFF);
            const __m512i one = _mm512_set1_epi64(1);
            const __m512i sixty_three = _mm512_set1_epi64(63);
            for (std::uint32_t w = 0; w < words; ++w) {
                std::uint64_t m = 0;
                for (std::uint32_t g = 0; g < 8; ++g) {
                    const std::uint32_t row = w * 64 + g * 8;
                    if (row >= n)
                        break;
                    const __mmask8 valid = static_cast<__mmask8>(n - row >= 8 ? 0xFF : (1u << (n - row)) - 1);
                    const __m512i idx = _mm512_and_si512(_mm512_maskz_loadu_epi64(valid, ents + row), low32);
                    const __m512i word = _mm512_srli_epi64(idx, 6);
                    const __m512i shift = _mm512_and_si512(idx, sixty_three);
                    __mmask8 pass = valid;
                    (tag_pass<Terms>(pass, valid, word, shift, one), ...);
                    m |= std::uint64_t{pass} << (g * 8);
                }
                bits[w] = m;
            }
            return words;
        }
        for (std::uint32_t w = 0; w < words; ++w) {
            const std::uint32_t base = w * 64;
            const std::uint32_t end = std::min<std::uint32_t>(64, n - base);
            std::uint64_t m = 0;
            for (std::uint32_t j = 0; j < end; ++j)
                m |= std::uint64_t{passes_bits(ents[base + j])} << j;
            bits[w] = m;
        }
        return words;
    }

    // Change-term runs take the world tick and advance it (see :change); others leave it alone.
    inline change_tick begin_run() noexcept {
        // Atomic: systems in one schedule wave run queries concurrently (:schedule).
        w_->enter_iteration();
        if constexpr (has_change_terms) {
            const change_tick since = slot_ != query_cache_set::none ? w_->queries_.last_run(slot_) : 0;
            run_tick_ = w_->tick_;
            return since;
        } else {
            return 0;
        }
    }
    inline void end_run(change_tick) noexcept {
        if constexpr (has_change_terms)
            if (slot_ != query_cache_set::none)
                w_->queries_.last_run(slot_) = run_tick_;
        w_->leave_iteration();
        if constexpr (has_change_terms) w_->finish_query();
    }
    // Whether chunk c of table t passes every changed/added term.
    inline bool chunk_changed(std::uint32_t t, std::uint32_t c, change_tick since) const noexcept {
        return (change_test<Terms>(t, c, since) && ...);
    }
    template <class Term> inline bool change_test(std::uint32_t t, std::uint32_t c, change_tick since) const noexcept {
        constexpr std::uint32_t id = W::template id_of<C<Term>>();
        if constexpr (detail::kind_of<Term> == detail::term_kind::changed)
            return w_->tables_.changed_tick(t, c, id) > since;
        else if constexpr (detail::kind_of<Term> == detail::term_kind::added)
            return w_->tables_.added_tick(t, c, id) > since;
        else
            return true;
    }
    // A visited chunk's write terms are stamped changed (per chunk, conservatively: before the body
    // runs and whether or not it writes).
    inline void stamp_writes(std::uint32_t t, std::uint32_t c) const noexcept {
        for_tracked_writes<false>(t, [&](auto id) { w_->tables_.stamp_changed(t, c, id, w_->tick_); });
    }

    template <class Fn> inline void for_tables(Fn &&fn) {
        const table_store &tables = w_->tables_;
        if (slot_ != query_cache_set::none) {
            for (std::uint32_t t : w_->queries_.refresh(slot_, tables))
                if (tables.header(t).rows != 0)
                    fn(t);
        } else {
            for (std::uint32_t t = 0; t < tables.table_count(); ++t)
                if (tables.header(t).rows != 0 && query_cache_set::matches(tables.mask(t), current_masks()))
                    fn(t);
        }
    }

    template <class Term> inline std::uint32_t offset_of(std::uint32_t t) const noexcept {
        if constexpr (detail::is_data_term<Term> && in_table<Term>)
            return w_->tables_.offset(t, W::template id_of<C<Term>>());
        else
            return table_store::absent;
    }

    // Row filters of non-table with/without terms.
    inline bool passes(entity e) const noexcept {
        return (row_test<Terms>(e) && ...);
    }
    // One tag filter's 8-row test for filter_bits.
    template <class Term>
    inline void tag_pass(__mmask8 &pass, __mmask8 valid, __m512i word, __m512i shift, __m512i one) const noexcept {
        if constexpr (tag_filter<Term>) {
            const std::span<const std::uint64_t> ws = w_->template store<C<Term>>().words();
            const __mmask8 inside = _mm512_mask_cmplt_epu64_mask(valid, word, _mm512_set1_epi64(static_cast<long long>(ws.size())));
            const __m512i got = _mm512_mask_i64gather_epi64(_mm512_setzero_si512(), inside, word, ws.data(), 8);
            const __mmask8 has = _mm512_mask_test_epi64_mask(inside, _mm512_srlv_epi64(got, shift), one);
            pass &= detail::kind_of<Term> == detail::term_kind::with ? has : static_cast<__mmask8>(~has);
        }
    }
    // passes() without short-circuit evaluation: every filter is tested and the results are
    // combined with &, so building a chunk's pass bits has no data-dependent branch.
    inline bool passes_bits(entity e) const noexcept {
        return (static_cast<unsigned>(row_test<Terms>(e)) & ... & 1u) != 0;
    }
    template <class Term> inline bool row_test(entity e) const noexcept {
        if constexpr (row_filter<Term>) {
            const bool has = w_->template store<C<Term>>().contains(e);
            return detail::kind_of<Term> == detail::term_kind::with ? has : !has;
        } else {
            return true;
        }
    }
    // Required (non-optional) data terms on non-table components.
    inline bool keyed_present(entity e) const noexcept {
        return (keyed_test<Terms>(e) && ...);
    }
    template <class Term> inline bool keyed_test(entity e) const noexcept {
        if constexpr (!in_table<Term> && (detail::kind_of<Term> == detail::term_kind::read ||
                                          detail::kind_of<Term> == detail::term_kind::write))
            return w_->template store<C<Term>>().contains(e);
        else
            return true;
    }

    template <class Term>
    static inline auto chunk_view(std::byte *region, std::uint32_t rows, std::uint32_t first) noexcept {
        using T = C<Term>;
        constexpr bool k = detail::is_const_term<Term>;
        constexpr layout L = W::template info_of<T>.kind;
        if constexpr (L == layout::aosoa)
            return make_columns<T, layout::soa, k>(region + std::size_t{first / aosoa_block} * aosoa_block * sizeof(T),
                                                   aosoa_block, first % aosoa_block);
        else
            return make_columns<T, L, k>(region, rows, first);
    }
    template <class Term>
    static inline auto chunk_arg(std::byte *base, std::uint32_t offset, std::uint32_t rows, std::uint32_t first) noexcept {
        if constexpr (!detail::is_data_term<Term>) {
            return std::tuple<>{};
        } else if constexpr (detail::is_optional_term<Term>) {
            using view = decltype(chunk_view<Term>(base, rows, first));
            return std::tuple<std::optional<view>>{offset == table_store::absent
                                                       ? std::optional<view>{}
                                                       : std::optional<view>{chunk_view<Term>(base + offset, rows, first)}};
        } else {
            return std::tuple{chunk_view<Term>(base + offset, rows, first)};
        }
    }

    template <class T, bool Optional> struct direct_holder {
        [[=std::meta::effects::region{^^std::remove_const_t<T>}]] T *p;
        inline decltype(auto) get() const noexcept {
            if constexpr (Optional)
                return p;
            else
                return (*p);
        }
        inline void commit() const noexcept {}
    };
    // Copied: a split-layout table value gathered into a local and, for writes, scattered back.
    template <class T, bool Const, bool Optional> struct copied_holder {
        std::remove_const_t<T> value;
        columns_t<std::remove_const_t<T>, W::template info_of<std::remove_const_t<T>>.kind, false> view;
        std::uint32_t index;
        bool present;
        inline decltype(auto) get() noexcept {
            if constexpr (Optional)
                return present ? static_cast<T *>(&value) : static_cast<T *>(nullptr);
            else
                return static_cast<T &>(value);
        }
        inline void commit() noexcept {
            if constexpr (!Const)
                if (present) detail::transfer_row<true>(value, view, index);
        }
    };

    // up<R, T>: a copy of the parent's T (whatever its backend and layout), or null.
    template <class T> struct parent_holder {
        T value{};
        bool present = false;
        inline const T *get() noexcept { return present ? &value : nullptr; }
        inline void commit() noexcept {}
    };

    template <class Term>
    inline auto entity_arg(entity e, std::byte *base, std::uint32_t offset, std::uint32_t rows, std::uint32_t i) const noexcept {
        using T = C<Term>;
        constexpr bool k = detail::is_const_term<Term>;
        constexpr bool opt = detail::is_optional_term<Term>;
        using Q = std::conditional_t<k, const T, T>;
        if constexpr (detail::kind_of<Term> == detail::term_kind::up) {
            parent_holder<T> h;
            const entity p = w_->template store<typename detail::term_traits<Term>::relation>().parent(e);
            if (!p.is_null())
                if (auto v = w_->template get<T>(p); v) {
                    h.value = *v;
                    h.present = true;
                }
            return std::tuple{h};
        } else if constexpr (!detail::is_data_term<Term>) {
            return std::tuple<>{};
        } else if constexpr (!in_table<Term>) {
            auto &s = w_->template store<T>();
            Q *p;
            if constexpr (k)
                p = s.find(e);
            else
                p = s.find_mut(e);
            return std::tuple{direct_holder<Q, opt>{p}};
        } else if constexpr (W::template info_of<T>.kind == layout::aos) {
            Q *p = offset == table_store::absent ? nullptr
                                                 : reinterpret_cast<Q *>(base + offset + std::size_t{i} * sizeof(T));
            return std::tuple{direct_holder<Q, opt>{p}};
        } else {
            constexpr layout L = W::template info_of<T>.kind;
            copied_holder<Q, k, opt> h{};
            h.present = offset != table_store::absent;
            h.index = i;
            if (h.present) {
                h.view = make_columns<T, L, false>(base + offset, rows);
                detail::transfer_row<false>(h.value, h.view, i);
            }
            return std::tuple{h};
        }
    }

    W *w_;
    std::uint32_t slot_;
    change_tick run_tick_ = 0;
};
}
