export module reisa:storage;
import std;
import :core;

export namespace reisa {
struct backend_stats {
    std::uint32_t size = 0;             // components held
    std::uint32_t capacity = 0;         // entity capacity
    std::size_t committed_bytes = 0;    // over every reservation of the backend
    std::uint64_t moves = 0;
    std::uint64_t probes = 0;
};

template <class B>
concept storage_backend =
    requires(B &b, const B &cb, entity e, const typename B::component_type &v,
             void (*visit)(entity, const typename B::component_type &)) {
        typename B::component_type;
        typename B::hot_header;
        requires fits_cache_line<typename B::hot_header>;
        { B::open(std::uint32_t{}) } -> std::same_as<result<B>>;
        { b.insert(e, v) } -> std::same_as<result<void>>;
        { b.erase(e) } -> std::same_as<result<void>>;
        { cb.contains(e) } -> std::same_as<bool>;
        { cb.find(e) } -> std::same_as<const typename B::component_type *>; // nullptr when absent
        { b.find_mut(e) } -> std::same_as<typename B::component_type *>;
        { cb.size() } -> std::same_as<std::uint32_t>;
        { b.clear() } -> std::same_as<void>;
        { cb.stats() } -> std::same_as<backend_stats>;
        { cb.for_each(visit) } -> std::same_as<void>;
    };
}
