export module reisa:schedule;
import std;
import :core;
import :meta;
import :table;
import :change;
import :query;
import :world;
import :command;

export namespace reisa {
struct allow_widened {};
struct system_access {
    component_mask reads{};
    component_mask writes{};
    component_mask changes{};
    component_mask filters{}; // with/without terms (no data access; schedule::advice reads them)
    component_mask loads{};   // components the body's effect summary reads (schedule::advice)
    bool commands = false, worker_commands = false;
    bool parallel = false;
    bool exclusive = false;
    std::string_view why_exclusive{};
};

namespace detail {
template <class T> inline constexpr bool is_query_v = false;
template <class W, class... Terms> inline constexpr bool is_query_v<query<W, Terms...>> = true;

template <class W> consteval std::uint32_t component_index(std::meta::info t) {
    t = std::meta::dealias(std::meta::remove_cvref(t));
    for (std::uint32_t i = 0; i < W::component_count; ++i)
        if (std::meta::dealias(W::component_types[i]) == t)
            return i;
    return ~0u;
}

template <class W> consteval void add_term(system_access &a, std::meta::info term) {
    using namespace std::meta;
    const info tmpl = template_of(term);
    const info arg = template_arguments_of(term)[0];
    if (tmpl == ^^optional) {
        add_term<W>(a, arg);
        return;
    }
    if (tmpl == ^^up) { // reads the relation and the parent's T
        for (info x : template_arguments_of(term))
            if (const std::uint32_t id = component_index<W>(x); id != ~0u)
                a.reads.set(id);
        return;
    }
    const std::uint32_t id = component_index<W>(arg);
    if (id == ~0u)
        return; // query::validate rejects unknown components
    if (tmpl == ^^write)
        a.writes.set(id);
    else if (tmpl == ^^read)
        a.reads.set(id);
    else if (tmpl == ^^changed || tmpl == ^^added) {
        a.reads.set(id);
        a.changes.set(id);
    }
    else if (tmpl == ^^with || tmpl == ^^without)
        a.filters.set(id); // archetype or row filters: no data access
}

template <class W> consteval system_access access_of(std::meta::info fn) {
    using namespace std::meta;
    system_access a;
    if (!is_function(fn))
        detail::reject("reisa: a system is a function (pass ^^name)", fn);
    for (info p : parameters_of(fn)) {
        const info t = type_of(p);
        const info base = dealias(remove_cvref(t));
        const bool lref = is_lvalue_reference_type(t);
        if (has_template_arguments(base) && template_of(base) == ^^query) {
            const auto args = template_arguments_of(base);
            if (dealias(args[0]) != dealias(^^W))
                detail::reject("reisa: a system's query belongs to another world", fn);
            for (std::size_t k = 1; k < args.size(); ++k)
                add_term<W>(a, args[k]);
        } else if (base == dealias(substitute(^^command_buffer, {^^W})) && lref) {
            a.commands = true;
        } else if (base == dealias(substitute(^^command_set, {^^W})) && lref) {
            a.worker_commands=true;
            a.exclusive=true;
            a.why_exclusive="all command buffers are reserved for chunk jobs";
        } else if (has_template_arguments(base) && template_of(base) == ^^hoshino::basic_executor && lref) {
            a.parallel = true;
        } else if (base == dealias(^^W) && lref) {
            a.exclusive = true;
            a.why_exclusive = "takes the whole world";
        } else if (const std::uint32_t id = component_index<W>(base);
                   id != ~0u && lref && W::infos[id].storage == backend_kind::singleton) {
            if (is_const(remove_reference(t)))
                a.reads.set(id);
            else
                a.writes.set(id);
        } else {
            detail::reject("reisa: unsupported system parameter (query, command_buffer&, executor&, resource& or world&)",
                           fn);
        }
    }

    if (a.worker_commands && !a.parallel)
        detail::reject("reisa: command_set requires an executor parameter",fn);
    if (a.parallel && a.commands)
        detail::reject("reisa: parallel systems cannot share one command buffer across workers", fn);
    // The compiler's effect summary of the body (see the header comment).
    effects::require(fn, effect_class::allocate | effect_class::io, "reisa: a system must not allocate or do I/O: ");
    effects::require(fn, effect_class::deallocate | effect_class::blocking | effect_class::throws |
                     effect_class::nondeterministic, "reisa: a system must be deterministic and nonblocking: ");
    if (has_effect_summary(fn) && is_widened(fn) && !annotation_of<allow_widened>(fn))
        detail::reject("reisa: widened effects serialize this system, split it or annotate [[=reisa::allow_widened{}]]",fn);
    if (!has_effect_summary(fn) || has_unknown_effects(fn)) {
        a.exclusive = true;
        a.why_exclusive = "its effect summary is unknown or incomplete";
        return a;
    }
    if (is_widened(fn)) {
        a.exclusive = true;
        a.why_exclusive = "its effect summary was widened (body too large to analyze)";
        return a;
    }
    for (const effect &r : effects_of(fn)) {
        const bool w = r.kind == effect_kind::write;
        if (r.root == root_kind::region) {
            const std::uint32_t id = component_index<W>(r.entity);
            if (id == ~0u)
                continue; // a region of the user's own
            if (r.kind == effect_kind::read)
                a.loads.set(id);
            if (w && !a.writes.test(id))
                detail::reject("reisa: the system writes a component through a column view without a write<T> term", fn);
            if (!w && r.kind == effect_kind::read && !a.writes.test(id) && !a.reads.test(id))
                detail::reject("reisa: the system reads a component without a term for it", fn);
        } else if (w && (r.root == root_kind::static_storage || r.root == root_kind::thread_storage ||
                         r.root == root_kind::hidden || r.root == root_kind::unknown)) {
            a.exclusive = true;
            a.why_exclusive = "it writes static, thread-local or unbounded storage";
        }
    }
    return a;
}

template <class W> consteval std::meta::info at_world(std::meta::info fn) {
    return std::meta::is_function_template(fn) ? std::meta::substitute(fn, {^^W}) : fn;
}

consteval bool conflicts(const system_access &a, const system_access &b) {
    if (a.exclusive || b.exclusive)
        return true;
    return a.writes.intersects(b.reads) || a.writes.intersects(b.writes) || b.writes.intersects(a.reads) ||
           a.changes.intersects(b.changes);
}
template <class W, std::size_t N> consteval std::vector<const char *> advice_of(const std::array<system_access, N> &access) {
    bool exclusive = false;
    for (const system_access &a : access)
        exclusive |= a.exclusive;
    std::vector<const char *> out;
    for (std::uint32_t c = 0; c < W::component_count; ++c) {
        const component_info &ci = W::infos[c];
        // `read` counts read terms and the reads in effect summaries: a write<T> term is
        // read-write, and only the summary shows whether the old value is ever loaded.
        std::uint32_t filtered = 0, read = 0, written = 0;
        for (const system_access &a : access) {
            filtered += a.filters.test(c);
            read += a.reads.test(c) || a.loads.test(c);
            written += a.writes.test(c);
        }
        const std::string_view name = W::component_names[c];
        if (ci.storage == backend_kind::tag && filtered != 0)
            out.push_back(std::define_static_string(std::format(
                "{}: an empty tag that {} system(s) filter on: [[=reisa::fragmenting{{}}]] makes the filter an "
                "archetype test that skips whole chunks (filtered_iter: reisa_fragmenting vs reisa_tag), at one "
                "row move per add or remove (tag_churn); keep the bitset tag if it changes every frame",
                name, filtered)));
        // An exclusive system may read anything, so "never read" cannot be shown.
        if (!exclusive && ci.storage == backend_kind::table && !ci.empty && read == 0 && written != 0)
            out.push_back(std::define_static_string(std::format(
                "{}: written by {} system(s) and read by none: [[=reisa::sparse_set{{}}]] takes it out of the "
                "archetype rows that other queries stream past, and adding or removing it moves no row "
                "(add_remove_churn)",
                name, written)));
    }
    return out;
}
}

template <class W, std::meta::info... Systems> class schedule {
public:
    static constexpr std::size_t system_count = sizeof...(Systems);
    static constexpr std::array<std::meta::info, system_count> systems{detail::at_world<W>(Systems)...};
    static constexpr std::array<system_access, system_count> access{detail::access_of<W>(detail::at_world<W>(Systems))...};

    // wave[i]: one past the latest earlier system that system i conflicts with.
    static constexpr std::array<std::uint32_t, system_count> wave = [] {
        std::array<std::uint32_t, system_count> w{};
        for (std::size_t i = 0; i < system_count; ++i)
            for (std::size_t j = 0; j < i; ++j)
                if (detail::conflicts(access[i], access[j]))
                    w[i] = std::max(w[i], w[j] + 1);
        return w;
    }();
    static constexpr std::uint32_t wave_count = [] {
        std::uint32_t n = 0;
        for (std::uint32_t v : wave)
            n = std::max(n, v + 1);
        return system_count == 0 ? 0u : n;
    }();
    static constexpr std::uint32_t widest = [] {
        std::uint32_t m = 0;
        for (std::uint32_t v = 0; v < wave_count; ++v) {
            std::uint32_t n = 0;
            for (std::uint32_t x : wave)
                n += x == v;
            m = std::max(m, n);
        }
        return m;
    }();

    // Storage advice for this schedule's components (detail::advice_of), one line per finding, for
    // a static_assert, a test or a tool to print. Empty when nothing applies.
    static constexpr std::span<const char *const> advice =
        std::define_static_array(detail::advice_of<W>(access));
    // Opt in at the schedule definition. Inspecting advice in tests stays silent.
    static consteval void warn_layout() {
        for (auto message : advice) std::constexpr_warning_str("reisa-layout", message);
    }

    template <std::uint32_t J>
    static result<apply_stats> run(W &w, hoshino::basic_executor<J> &ex, command_set<W> &cmds) noexcept {
        if (w.iterating()) return std::unexpected(error::structural_change_during_iteration);
        if (cmds.workers() < widest)
            return std::unexpected(error::invalid_argument);
        for(const auto& system:access)
            if(system.worker_commands && cmds.workers()<ex.concurrency()) return std::unexpected(error::invalid_argument);
        template for (constexpr std::uint32_t v : std::views::iota(0u, wave_count)) {
            static constexpr auto members = std::define_static_array(members_of_wave(v));
            // Queries are made and refreshed serially: either may write the query cache.
            template for (constexpr std::uint32_t s : members)
                warm<s>(w);
            w.begin_wave();
            if constexpr (members.size() == 1) {
                call<members[0]>(w, ex, cmds, 0);
            } else {
                ex.parallel_for(static_cast<std::uint32_t>(members.size()), [&](std::uint32_t k) {
                    template for (constexpr std::size_t m : std::views::iota(std::size_t{0}, members.size()))
                        if (k == m)
                            call<members[m]>(w, ex, cmds, static_cast<std::uint32_t>(m));
                });
            }
            w.end_wave();
        }
        return cmds.apply(w);
    }

private:
    static consteval std::vector<std::uint32_t> members_of_wave(std::uint32_t v) {
        std::vector<std::uint32_t> out;
        for (std::uint32_t i = 0; i < system_count; ++i)
            if (wave[i] == v)
                out.push_back(i);
        return out;
    }

    template <std::uint32_t S> static void warm(W &w) noexcept {
        template for (constexpr std::meta::info p : std::meta::parameters_of(systems[S])) {
            using P = std::remove_cvref_t<typename[:std::meta::type_of(p):]>;
            if constexpr (detail::is_query_v<P>)
                P::make(w).prepare();
        }
    }

    template <std::meta::info P, class E>
    static decltype(auto) argument(W &w, E &ex, command_buffer<W> &buf,command_set<W>& cmds) noexcept {
        using T = typename[:std::meta::type_of(P):];
        using B = std::remove_cvref_t<T>;
        if constexpr (detail::is_query_v<B>)
            return B::make(w);
        else if constexpr (std::is_same_v<B, command_buffer<W>>)
            return static_cast<command_buffer<W> &>(buf);
        else if constexpr (std::is_same_v<B, command_set<W>>)
            return (cmds);
        else if constexpr (std::is_same_v<B, E>)
            return static_cast<E &>(ex);
        else if constexpr (requires { B::max_jobs; })
            static_assert(false, "reisa: a system's executor parameter must be the executor type passed to run()");
        else if constexpr (std::is_same_v<B, W>)
            return static_cast<W &>(w);
        else if constexpr (std::is_const_v<std::remove_reference_t<T>>)
            return static_cast<const B &>(std::as_const(w).template resource<B>());
        else
            return static_cast<B &>(w.template resource<B>());
    }

    template <std::uint32_t S, class E> static void call(W &w, E &ex, command_set<W> &cmds, std::uint32_t slot) noexcept {
        command_buffer<W> &buf = cmds.buffer(slot);
        if constexpr(access[S].worker_commands) {
            for(unsigned i=0;i<cmds.workers();++i) cmds.buffer(i).begin(S,0);
        } else buf.begin(S, 0);
        constexpr auto [...params] = [] consteval {
            std::array<std::meta::info, std::meta::parameters_of(systems[S]).size()> out{};
            std::ranges::copy(std::meta::parameters_of(systems[S]), out.begin());
            return out;
        }();
        [:systems[S]:](argument<params>(w, ex, buf,cmds)...);
    }
};
}
