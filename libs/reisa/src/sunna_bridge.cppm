export module reisa.sunna;
import std;
import reisa;
import sunna;
import hoshino;

namespace reisa::detail {
template <class W,class Extra,bool Resources> consteval std::vector<std::meta::info> replicated_of() {
    std::vector<std::meta::info> out;
    unsigned listed=0;
    template for (constexpr std::meta::info t : W::component_types) {
        using T=[:t:];
        constexpr auto count=Extra::template count<T>;
        listed+=count;
        static_assert(count + unsigned(W::template replicated<T>) <= 1, "reisa.sunna: duplicate replica inclusion");
        if constexpr (count || W::template replicated<T>) {
            constexpr auto kind=W::template info_of<T>.storage;
            static_assert(kind==backend_kind::table || kind==backend_kind::sparse_set ||
                          (kind==backend_kind::singleton && !std::is_empty_v<T>),
                          "reisa.sunna: replication requires fixed entity storage or a nonempty resource");
            if constexpr ((kind==backend_kind::singleton)==Resources) out.push_back(t);
        }
    }
    if (listed!=Extra::size) throw "reisa.sunna: included type outside the world schema";
    return out;
}

consteval std::string component_tag(std::meta::info t) {
    // Encode punctuation too, so namespaces and template arguments cannot collide.
    std::string name{"c"};
    constexpr std::string_view digits{"0123456789abcdef"};
    for (unsigned char c : std::meta::display_string_of(std::meta::dealias(t))) {
        name += digits[c >> 4];
        name += digits[c & 15];
    }
    return name + "_" + std::to_string(detail::schema_id(t));
}

inline constexpr std::uint32_t bit_words(std::uint32_t n) noexcept { return n / 64 + (n % 64 != 0); }
}

export namespace reisa {
template <class... T> struct local_only {
    template <class U> static constexpr unsigned count = (0u + ... + unsigned(std::same_as<T, U>));
    static constexpr auto size = sizeof...(T);
};
template <class... T> struct reconstructed : local_only<T...> {};

// Store alongside replicated data. One cursor per stable consumer.
struct revision_cursor {
    entity owner{};
    std::uint32_t seen{};
    constexpr bool consume(entity current, std::uint32_t revision) noexcept {
        if(owner==current && revision==seen) return false;
        owner=current;
        seen=revision;
        return true;
    }
};

// Parent is a replicated component with an entity member named parent.
template<class R,class Parent,class W>
result<void> rebuild_parents(W& w) noexcept {
    if(w.iterating()) return std::unexpected(error::structural_change_during_iteration);
    auto link=[&](entity e) noexcept {
        auto value=w.template get<Parent>(e);
        return value ? value->parent : entity::null();
    };
    // Exclusive stores reserve one node per world slot. Each child uses at most one edge.
    for(unsigned i=0;i<w.capacity();++i) {
        auto child=w.at(i);
        if(child.is_null()) continue;
        unsigned depth=0;
        for(auto p=link(child);!p.is_null();p=link(p)) {
            if(!w.alive(p)) return std::unexpected(error::invalid_relation);
            if(p==child) return std::unexpected(error::cycle_detected);
            if(++depth>=W::template info_of<R>.relation_depth) return std::unexpected(error::capacity_exhausted);
        }
    }
    for(unsigned i=0;i<w.capacity();++i) {
        auto e=w.at(i);
        if(!w.template parent<R>(e).is_null()) w.template detach<R>(e)??;
    }
    for(unsigned i=0;i<w.capacity();++i) {
        auto e=w.at(i);
        if(!e.is_null()) if(auto p=link(e);!p.is_null()) w.template attach<R>(e,p)??;
    }
    return {};
}

template<class... T> struct replicate : local_only<T...> {};

template <class W,class Extra=replicate<>,class Context=void> struct replica_layout {
    // define_aggregate completes a class only from a scope that encloses it with no class in
    // between, so the state is a member of this template and replica_state<W> names it.
    struct state;
    static_assert(W::declared_capacity, "reisa.sunna: the schema must name reisa::capacity<N> (the image is N slots)");
    static constexpr std::uint32_t slots = W::default_capacity;
    static constexpr auto components = std::define_static_array(detail::replicated_of<W,Extra,false>());
    static constexpr auto resources=std::define_static_array(detail::replicated_of<W,Extra,true>());
    static_assert(!components.empty() || !resources.empty(), "reisa.sunna: no replicated state");

    static consteval std::vector<std::meta::info> members() {
        using namespace std::meta;
        const info rep = reflect_constant(::sunna::replicated);
        auto array_of = [](info element, std::size_t n) {
            return substitute(^^std::array, {element, reflect_constant(n)});
        };
        const info u32 = ^^std::uint32_t, u64 = ^^std::uint64_t;
        std::vector<info> m;
        m.push_back(data_member_spec(array_of(u32, 4), {.name = "entity_meta", .annotations = {rep}}));
        m.push_back(data_member_spec(array_of(u32, slots), {.name = "entity_slots", .annotations = {rep}}));
        m.push_back(data_member_spec(array_of(u32, slots), {.name = "entity_free", .annotations = {rep}}));
        std::vector<std::string> tags;
        for (info t : components) {
            const std::string tag = detail::component_tag(t);
            if (std::ranges::find(tags, tag) != tags.end()) throw "reisa: replica name collision";
            tags.push_back(tag);
            m.push_back(data_member_spec(array_of(u64, detail::bit_words(slots)),
                                         {.name = tag + "_present", .annotations = {rep}}));
            if (!is_empty_type(t))
                m.push_back(data_member_spec(array_of(array_of(^^unsigned char, size_of(t)), slots),
                                             {.name = tag + "_values", .annotations = {rep}}));
        }
        for (info t : resources) {
            const auto tag=detail::component_tag(t);
            if (std::ranges::find(tags,tag)!=tags.end()) throw "reisa: replica name collision";
            tags.push_back(tag);
            m.push_back(data_member_spec(array_of(^^unsigned char,size_of(t)),{.name=tag+"_resource",.annotations={rep}}));
        }
        m.push_back(data_member_spec(add_pointer(^^W), {.name = "world"}));
        if constexpr(!std::is_void_v<Context>)
            m.push_back(data_member_spec(add_pointer(^^Context), {.name="context"}));
        return m;
    }
    consteval { std::meta::define_aggregate(^^state, members()); }

    // The k-th replicated component's members.
    template <std::size_t K> static consteval std::meta::info member(std::string_view suffix) {
        const std::string name = detail::component_tag(suffix=="_resource" ? resources[K] : components[K]) + std::string(suffix);
        for (std::meta::info m : std::meta::nonstatic_data_members_of(^^state, std::meta::access_context::unchecked()))
            if (std::meta::identifier_of(m) == name)
                return m;
        return {};
    }
};

template <class W,class Extra=replicate<>,class Context=void> using replica_state = typename replica_layout<W,Extra,Context>::state;

// Writes world `w` into `s` (every replicated member; unused bytes zero). Each component is read
// by one query over its tables or sparse set.
template <class W,class Extra=replicate<>,class Context=void> inline result<void> save_replica(W &w, replica_state<W,Extra,Context> &s) noexcept {
    if (w.iterating()) return std::unexpected(error::structural_change_during_iteration);
    using L = replica_layout<W,Extra,Context>;
    if (w.capacity() != L::slots) return std::unexpected(error::invalid_argument);
    template for (constexpr auto k : std::views::iota(std::size_t{0}, L::resources.size())) {
        using T=[:L::resources[k]:];
        std::memcpy(s.[:L::template member<k>("_resource"):].data(), &w.template resource<T>(), sizeof(T));
    }
    w.export_entities(s.entity_slots, s.entity_free, s.entity_meta);
    template for (constexpr std::size_t k : std::views::iota(std::size_t{0}, L::components.size())) {
        using T = [:L::components[k]:];
        auto &present = s.[:L::template member<k>("_present"):];
        present = {};
        if constexpr (!std::is_empty_v<T>) {
            auto &values = s.[:L::template member<k>("_values"):];
            std::memset(static_cast<void *>(values.data()), 0, sizeof values);
            w.template query<reisa::read<T>>().each([&](entity e, const T &v) {
                const std::uint32_t i = e.index();
                std::memcpy(values[i].data(), &v, sizeof(T));
                present[i / 64] |= std::uint64_t{1} << (i % 64);
            });
        } else {
            w.template query<reisa::with<T>>().each([&](entity e) {
                const std::uint32_t i = e.index();
                present[i / 64] |= std::uint64_t{1} << (i % 64);
            });
        }
    }
    return {};
}

enum class restore_mode { differential, replace };
struct replica_restore_stats {
    std::uint64_t examined{}, written{}, inserted{}, removed{}, unchanged{};
};
template <class W,class Extra=replicate<>,class Context=void> inline result<void> load_replica(
        W &w, const replica_state<W,Extra,Context> &s, restore_mode mode=restore_mode::differential,
        replica_restore_stats* stats=nullptr) noexcept {
    if(stats) *stats={};
    if (w.iterating()) return std::unexpected(error::structural_change_during_iteration);
    using L = replica_layout<W,Extra,Context>;
    if (w.capacity() != L::slots) return std::unexpected(error::invalid_argument);
    constexpr std::uint32_t words = detail::bit_words(L::slots);
    std::array<std::uint64_t, words> held{};
    // Validate generations and the free FIFO before the first structural mutation.
    const auto [fresh, live, available, retired] = s.entity_meta;
    if (fresh > L::slots || std::uint64_t{live} + available + retired != fresh)
        return std::unexpected(error::invalid_argument);
    // Build one validity mask per 64 slots. Unused high bits stay zero,
    // so the same test rejects both dead handles and out-of-range bits.
    std::array<std::uint64_t, words> alive_bits{};
    auto issued=std::span(s.entity_slots).first(fresh);
    if(!entity_pool::validate_slots(issued,live,retired,entity::max_generation,
                                    [&](auto q,auto bits) { alive_bits[q]=bits; }) ||
       !entity_pool::validate_fifo(issued,std::span(s.entity_free).first(available),entity::max_generation,
                                   [&](unsigned i) {
                                       const auto bit=std::uint64_t{1} << (i%64);
                                       auto &word=held[i/64];
                                       return !(std::exchange(word,word|bit)&bit);
                                   }))
        return std::unexpected(error::invalid_argument);
    unsigned invalid=0;
    for (std::uint32_t i = fresh; i < L::slots; ++i) invalid |= s.entity_slots[i];
    for (std::uint32_t i = available; i < L::slots; ++i) invalid |= s.entity_free[i];
    std::uint64_t invalid_presence = 0, missing = 0;
    component_mask columns{};
    bool tables_only = true;
    template for (constexpr std::size_t k : std::views::iota(std::size_t{0}, L::components.size())) {
        const auto &present = s.[:L::template member<k>("_present"):];
        using T = [:L::components[k]:];
        if constexpr (W::template in_table<T>) columns.set(W::template id_of<T>());
        else tables_only = false;
        for (std::uint32_t q = 0; q < words; ++q) {
            invalid_presence |= present[q] & ~alive_bits[q];
            missing |= alive_bits[q] & ~present[q];
        }
    }
    if (invalid || invalid_presence) return std::unexpected(error::invalid_argument);
    // Only the structural diff is redundant here. Always overwrite every
    // replicated value through the usual tracked query, even after rewind.
    const auto slots = std::span{s.entity_slots}.first(fresh);
    const bool same = tables_only && live == fresh && !missing && w.matches_dense_replica(slots, columns);
    if (!same) {
        w.check_import_tables(slots, [&](std::uint32_t i, auto check) noexcept {
            template for (constexpr std::size_t k : std::views::iota(std::size_t{0}, L::components.size())) {
                using T = [:L::components[k]:];
                if constexpr (W::template in_table<T>) {
                    const auto &present = s.[:L::template member<k>("_present"):];
                    check(W::template id_of<T>(), bool((present[i / 64] >> (i % 64)) & 1u));
                }
            }
        })??;
        w.import_entities(s.entity_slots, s.entity_free, s.entity_meta)??;
    }
    template for (constexpr std::size_t k : std::views::iota(std::size_t{0}, L::components.size())) {
        using T = [:L::components[k]:];
        const auto &present = s.[:L::template member<k>("_present"):];
        if (!same) {
            held = {};
            w.template query<reisa::with<T>>().each([&](entity e) {
                const std::uint32_t i = e.index();
                held[i / 64] |= std::uint64_t{1} << (i % 64);
            });
            for (std::uint32_t q = 0; q < words; ++q) {
                for (std::uint64_t diff = held[q] ^ present[q]; diff != 0; diff &= diff - 1) {
                    const std::uint32_t i = q * 64 + static_cast<std::uint32_t>(std::countr_zero(diff));
                    const entity e = w.at(i);
                    if (e.is_null())
                        return std::unexpected(error::invalid_argument);
                    result<void> r{};
                    if ((present[q] >> (i % 64)) & 1u)
                        r = w.insert(e, T{}); // the value is written below
                    else
                        r = w.template remove<T>(e);
                    if (!r) return r;
                    if(stats) {
                        if((present[q] >> (i % 64)) & 1u) ++stats->inserted;
                        else ++stats->removed;
                    }
                }
            }
        }
        if constexpr (!std::is_empty_v<T>) {
            const auto &values = s.[:L::template member<k>("_values"):];
            if(mode==restore_mode::replace) {
                w.template query<reisa::write<T>>().each([&](entity e,T& v) {
                    std::memcpy(&v,values[e.index()].data(),sizeof(T));
                    if(stats) { ++stats->examined; ++stats->written; }
                });
            } else {
                result<void> status{};
                w.template query<reisa::read<T>>().each([&](entity e,const T& v) {
                    if(!status) return;
                    auto& bytes=values[e.index()];
                    if(stats) ++stats->examined;
                    if(std::memcmp(&v,bytes.data(),sizeof(T))==0) {
                        if(stats) ++stats->unchanged;
                        return;
                    }
                    status=w.set(e,std::bit_cast<T>(bytes));
                    if(stats && status) ++stats->written;
                });
                if(!status) return status;
            }
        }
    }
    template for (constexpr auto k : std::views::iota(std::size_t{0}, L::resources.size())) {
        using T=[:L::resources[k]:];
        auto& dst=w.template resource<T>();
        auto* bytes=s.[:L::template member<k>("_resource"):].data();
        if(stats) ++stats->examined;
        if(mode==restore_mode::replace || std::memcmp(&dst,bytes,sizeof(T))) {
            std::memcpy(&dst,bytes,sizeof(T));
            if(stats) ++stats->written;
        } else if(stats) ++stats->unchanged;
    }
    return {};
}

// Each excluded static component has exactly one role. The rebuild hook runs
// after every load, including a correction with zero replay ticks.
template <class W, class Sim, class Local = local_only<>, class Derived = reconstructed<>, class Extra=replicate<>,class Context=void>
struct replicated_game {
    using state = replica_state<W,Extra,Context>;
    static constexpr auto disclosure = Sim::disclosure;
    static constexpr bool verify_snapshots = [] {
        if constexpr (requires { Sim::verify_snapshots; })
            return bool(Sim::verify_snapshots);
        return false;
    }();
    static_assert(disclosure==::sunna::input_disclosure::shared,
                  "the Reisa world bridge replays shared simulation inputs");
    using input = typename Sim::input;
    consteval {
        template for (constexpr auto t : W::component_types) {
            using T = [:t:];
            static_assert(unsigned(W::template replicated<T>) + Extra::template count<T> + Local::template count<T> + Derived::template count<T> == 1,
                          "reisa.sunna: classify every component exactly once as replicated, local_only or reconstructed");
        }
        static_assert(replica_layout<W,Extra,Context>::components.size() + replica_layout<W,Extra,Context>::resources.size() + Local::size + Derived::size == W::component_count,
                      "reisa.sunna: policy lists a type outside the world schema");
        static_assert(!Derived::size || requires(W &w, ::sunna::tick t) {
            { Sim::reconstruct(w, t) } noexcept -> std::same_as<result<void>>;
        }, "reisa.sunna: reconstructed state requires a deterministic reconstruct(world, image_tick) hook");
    }

    // Writes the image of `w` into caller storage. A state holds every slot of every replicated
    // column, so prefer this (or fill) over bind for large worlds.
    template<class C=Context> requires (!std::is_void_v<C> && std::same_as<C,Context>)
    static result<void> bind_into(W& w,C& ctx,state& s) noexcept {
        save_replica<W,Extra,Context>(w,s)??;
        s.world=&w;
        s.context=&ctx;
        return {};
    }
    static inline result<void> bind_into(W &w,state& s) noexcept requires std::is_void_v<Context> {
        save_replica<W,Extra,Context>(w, s)??;
        s.world = &w;
        return {};
    }
    // The image as a value, built in the returned object (no second copy inside bind).
    template<class C=Context> requires (!std::is_void_v<C> && std::same_as<C,Context>)
    static result<state> bind(W& w,C& ctx) noexcept {
        result<state> out{std::in_place};
        if(auto bound=bind_into(w,ctx,*out);!bound) out=std::unexpected(bound.error());
        return out; // the only return: named return value elision
    }
    static inline result<state> bind(W &w) noexcept requires std::is_void_v<Context> {
        result<state> out{std::in_place};
        if(auto bound=bind_into(w,*out);!bound) out=std::unexpected(bound.error());
        return out; // the only return: named return value elision
    }
    // A session initializer for open_with: the image is written straight into the session's
    // heap storage. `w` (and `ctx`) must outlive the open call.
    template<class C=Context> requires (!std::is_void_v<C> && std::same_as<C,Context>)
    static auto fill(W& w,C& ctx) noexcept {
        return [&w,&ctx](state& s) noexcept -> ::sunna::result<void> {
            if(!bind_into(w,ctx,s)) return std::unexpected(::sunna::error::invalid_argument);
            return {};
        };
    }
    static auto fill(W& w) noexcept requires std::is_void_v<Context> {
        return [&w](state& s) noexcept -> ::sunna::result<void> {
            if(!bind_into(w,s)) return std::unexpected(::sunna::error::invalid_argument);
            return {};
        };
    }

    static inline result<void> restore(state &s, ::sunna::tick image_tick) noexcept {
        if (!s.world) return std::unexpected(error::invalid_argument);
        if constexpr(!std::is_void_v<Context>) if(!s.context) return std::unexpected(error::invalid_argument);
        W &w = *s.world;
        auto restored = load_replica<W,Extra,Context>(w, s);
        if constexpr (Derived::size != 0)
            if (restored) restored = Sim::reconstruct(w, image_tick);
        if constexpr(!std::is_void_v<Context>) {
            if(restored) restored=Sim::reset_context(w,*s.context,image_tick);
        }
        if (!restored && w.trace())
            w.trace().on_trace({.kind = trace_kind::replica_load_failed, .value = static_cast<std::uint64_t>(restored.error())});
        return restored;
    }

    static inline result<void> step(state &s, std::span<const input> in, ::sunna::tick t) noexcept {
        restore(s, t - 1)??;
        advance(*s.world,in,t,s)??;
        return save_replica<W,Extra,Context>(*s.world, s);
    }

    // Only the authority owns a continuously resident, validated world.
    static result<void> forward(state& s,std::span<const input> in,::sunna::tick t) noexcept {
        if constexpr(Derived::size) Sim::reconstruct(*s.world,t-1)??;
        advance(*s.world,in,t,s)??;
        return save_replica<W,Extra,Context>(*s.world,s);
    }

    // Opt-in client policy for deep corrections. Both worlds must have identical
    // configuration and be exclusively owned by the client. Only replicated
    // and deterministically rebuilt components can survive a world exchange.
    struct staged_replay {
        std::reference_wrapper<W> scratch;
        Context* scratch_context{};
        template<class Inputs>
        result<void> run(state &next, state &prior, ::sunna::tick start, ::sunna::tick end,
                         Inputs inputs) noexcept {
            static_assert(!Local::size, "staging cannot transfer client-local components");
            auto &w=scratch.get();
            auto *live=next.world;
            if (!live || live==&w || end<start) return std::unexpected(error::invalid_argument);
            if (&next == &prior) return std::unexpected(error::invalid_argument);
            if constexpr(!std::is_void_v<Context>) {
                if(!scratch_context || !next.context || next.context==scratch_context) return std::unexpected(error::invalid_argument);
                std::swap(next.context,scratch_context);
            }
            next.world=&w;
            auto restored=restore(next,start);
            next.world=live;
            if constexpr(!std::is_void_v<Context>) {
                std::swap(next.context,scratch_context);
            }
            restored??;
            if (end-start <= 1) prior=next;
            for (::sunna::tick i=0;i<end-start;++i) {
                if (i && start+i+1==end) save_replica<W,Extra,Context>(w,prior)??;
                if constexpr (Derived::size) {
                    if (i) Sim::reconstruct(w,start+i)??;
                }
                advance(w,inputs(start+i+1),start+i+1,next,scratch_context)??;
            }
            if (end!=start) save_replica<W,Extra,Context>(w,next)??;
            // Read the active binding from client.current() after publication.
            next.world=prior.world=&w;
            if constexpr(!std::is_void_v<Context>) {
                std::swap(next.context,scratch_context);
                prior.context=next.context;
            }
            scratch=std::ref(*live);
            return {};
        }
    };
private:
    static result<void> advance(W &w, std::span<const input> in, ::sunna::tick t,const state& binding,Context* scratch=nullptr) noexcept {
        if constexpr(!std::is_void_v<Context>) {
            auto& ctx=scratch ? *scratch : *binding.context;
            static_assert(noexcept(Sim::step(w,in,t,ctx)));
            if constexpr(std::is_void_v<decltype(Sim::step(w,in,t,ctx))>) Sim::step(w,in,t,ctx);
            else Sim::step(w,in,t,ctx)??;
        } else if constexpr (std::is_void_v<decltype(Sim::step(w, in, t))>)
            Sim::step(w, in, t);
        else
            Sim::step(w, in, t)??;
        return {};
    }
};
template<class W,class Policy,unsigned Limit> class projection_bridge {
    static_assert(Limit>0);
    using value=typename Policy::value;
    static_assert(sunna::wire_type<value>,"projections require a wire-safe public value");
    using stream=typename Policy::stream;
    struct entry {
        entity id{};
        sunna::stream_sender<value,stream> sender{};
        bool refresh{}, bound{};
    };
    std::array<entry,Limit> visible_{};
    std::array<entity,2*Limit> wanted_{};
    unsigned bound_count_{};
    bool truncated_{};
    unsigned count_{};
    unsigned peer_, sequence_{};
    entity resume_{};
public:
    explicit projection_bridge(unsigned peer) noexcept : peer_(peer) {}
    unsigned size() const noexcept { return bound_count_; }
    bool truncated() const noexcept { return truncated_; }
    void invalidate() noexcept {
        for(unsigned i=0;i<count_;++i) visible_[i].refresh=true;
    }
    void mark(entity e) noexcept {
        auto end=visible_.begin()+count_;
        auto it=std::lower_bound(visible_.begin(),end,e,[](auto& slot,entity id){return slot.id<id;});
        if(it!=end && it->id==e) it->sender.mark();
    }
    template<class Retire,class Bind,class Update>
    sunna::result<void> publish(const W& w,unsigned tick,std::span<const entity> candidates,
                                Retire retire,Bind bind,Update update) noexcept {
        unsigned n=0;
        truncated_=false;
        auto rank=[&](entity a,entity b) noexcept {
            if constexpr(requires {Policy::priority(w,peer_,a);}) {
                auto left=Policy::priority(w,peer_,a),right=Policy::priority(w,peer_,b);
                if(left!=right) return left>right;
            }
            return a<b;
        };
        // Compact every Limit extra candidates. The best K distinct keys of
        // each prefix suffice for the next merge, regardless of input order.
        auto compact=[&]() noexcept {
            auto end=wanted_.begin()+n;
            if(!std::is_sorted(wanted_.begin(),end,rank)) std::sort(wanted_.begin(),end,rank);
            n=std::unique(wanted_.begin(),end)-wanted_.begin();
            if(n>Limit) {n=Limit;truncated_=true;}
        };
        for(auto e:candidates) {
            if(!w.alive(e) || !Policy::visible(w,peer_,e)) continue;
            wanted_[n++]=e;
            if(n==wanted_.size()) compact();
        }
        compact();
        if constexpr(requires(entity e){Policy::priority(w,peer_,e);})
            std::sort(wanted_.begin(),wanted_.begin()+n);
        auto key=[](entity e){return sunna::stream_key{e.index(),e.generation()};};
        unsigned keep=0,probe=0;
        for(unsigned i=0;i<count_;++i) {
            auto& slot=visible_[i];
            while(probe<n && wanted_[probe]<slot.id) ++probe;
            if(probe<n && wanted_[probe]==slot.id) {
                if(keep!=i) visible_[keep]=slot;
                ++keep;
            } else if(slot.bound) {
                auto result=retire(key(slot.id));
                if(!result) {
                    if(keep!=i) std::move(visible_.begin()+i,visible_.begin()+count_,visible_.begin()+keep);
                    count_=keep+count_-i;
                    return std::unexpected(result.error());
                }
                --bound_count_;
            }
        }
        // Merge survivors backwards. Unsent entries have no remote binding.
        for(unsigned i=n;i--;) {
            if(keep && visible_[keep-1].id==wanted_[i]) {
                --keep;
                if(i!=keep) visible_[i]=visible_[keep];
            } else visible_[i]=entry{wanted_[i],{},true,false};
        }
        count_=n;
        // A full bind has priority over replaceable updates. With a one-record
        // budget, a busy first slot must not starve later new or dirty slots.
        auto deliver=[&](auto& sink,auto message) noexcept -> sunna::result<void> {
            message.sequence=sequence_+1;
            sink(message)??;
            ++sequence_;
            return {};
        };
        std::bitset<Limit> bound{};
        for(unsigned i=0;i<n;++i) {
            auto e=wanted_[i];
            auto& slot=visible_[i];
            if(!slot.refresh) continue;
            auto projected=Policy::project(w,peer_,e);
            auto sent=slot.sender.publish(key(e),tick,projected,[&](auto m) noexcept {return deliver(bind,m);},true);
            if(!sent) return std::unexpected(sent.error());
            if(!slot.bound) {slot.bound=true;++bound_count_;}
            visible_[i].refresh=false;
            bound[i]=true;
        }
        unsigned i=0;
        if(!resume_.is_null())
            i=std::lower_bound(wanted_.begin(),wanted_.begin()+n,resume_)-wanted_.begin();
        for(unsigned scanned=0;scanned<n;++scanned,++i) {
            if(i==n) i=0;
            if(bound[i]) continue;
            auto e=wanted_[i];
            if constexpr(requires {Policy::period(w,peer_,e);}) {
                const unsigned period=Policy::period(w,peer_,e);
                if(period>1 && tick%period!=e.index()%period) continue;
            }
            auto projected=Policy::project(w,peer_,e);
            auto sent=visible_[i].sender.publish(key(e),tick,projected,
                [&](auto m) noexcept {return deliver(update,m);});
            if(!sent) {
                resume_=e;
                return std::unexpected(sent.error());
            }
        }
        resume_={};
        return {};
    }
};

template<class W,class Sim,unsigned Seats,unsigned Window=0>
class world_turns {
    static_assert(Seats && Window<65535);
public:
    using inputs=std::array<typename Sim::input,Seats>;
    using confirmation=sunna::turn_confirmation<inputs>;
    consteval {
        std::meta::effects::require(^^Sim::advance,hoshino::impure_effects,"turn simulation must be pure: ");
    }
private:
    std::reference_wrapper<W> world_;
    rollback_ring ring_;
    struct row { inputs commands; std::uint64_t digest; };
    // One slot more than Window, so lockstep (Window=0) still has a valid ring.
    sunna::reconciler<row,Window+1> pending_{};
    explicit world_turns(W& w):world_(w) {}
    result<std::uint64_t> apply(const inputs& in,std::uint64_t t) noexcept {
        W& w=world_.get();
        static_assert(noexcept(Sim::advance(w,in,t)));
        if constexpr(std::is_void_v<decltype(Sim::advance(w,in,t))>) Sim::advance(w,in,t);
        else {
            result<void> step=Sim::advance(w,in,t);
            if(!step) {
                ring_.restore(w,t-1)??;
                return std::unexpected(step.error());
            }
        }
        auto saved=ring_.save(w,t);
        if(!saved) {
            ring_.restore(w,t-1)??;
            return std::unexpected(saved.error());
        }
        return world_hash(w).lo;
    }
public:
    static result<world_turns> open(W& w,std::size_t max_bytes) noexcept {
        world_turns driver(w);
        driver.ring_=rollback_ring::open({.slots=Window+2,.bytes_per_slot=max_bytes})??;
        driver.ring_.save(w,0)??;
        return driver;
    }
    auto confirmed() const noexcept { return pending_.confirmed(); }
    auto predicted() const noexcept { return pending_.head(); }
    // The authority provides the complete canonical seat array.
    result<confirmation> confirm(const inputs& in) noexcept {
        if(pending_.depth() || confirmed()>=~std::uint64_t{}-1) return std::unexpected(error::invalid_argument);
        auto t=confirmed()+1;
        auto digest=apply(in,t)??;
        pending_.confirm(t);
        return confirmation{t,in,digest};
    }
    result<void> predict(const inputs& in) noexcept {
        if(pending_.depth()==Window || predicted()>=~std::uint64_t{}-1) return std::unexpected(error::capacity_exhausted);
        auto digest=apply(in,predicted()+1)??;
        if(!pending_.push({in,digest})) return std::unexpected(error::capacity_exhausted);
        return {};
    }
    result<unsigned> reconcile(const confirmation& c) noexcept {
        if(!c.valid() || c.turn!=confirmed()+1 || c.turn==~std::uint64_t{})
            return std::unexpected(error::invalid_argument);
        const auto depth=pending_.depth();
        if(depth) {
            const auto& first=pending_[c.turn];
            if(first.commands==c.commands && first.digest==c.digest) {
                pending_.confirm(c.turn);
                return 0;
            }
        }
        return pending_.correct_next(
            [&](auto t) noexcept { return ring_.restore(world_.get(),t); },
            [&]() noexcept -> result<void> {
                auto digest=apply(c.commands,c.turn)??;
                if(digest==c.digest) return {};
                ring_.restore(world_.get(),confirmed())??;
                return std::unexpected(error::malformed_delta);
            },
            [&](const row &prior) noexcept { return predict(prior.commands); });
    }
};
}
