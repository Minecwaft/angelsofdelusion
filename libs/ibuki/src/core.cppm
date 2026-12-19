export module ibuki:core;
import std;
import hoshino;

export namespace ibuki {
enum class error : std::uint8_t {
    invalid_argument,
    capacity_exhausted,
    reserve_failed,
    worker_failed,
    queue_full,
    scratch_too_small,
    commit_failed,
    stale_id,        // a slot holds another generation of the same id
    already_present, // the same id appears twice
};
template <class T> using result = hoshino::result<T, error>;
// A generational id (reisa::entity, hoshino::handle-like): a slot index, a nonzero generation
// for live ids, a null value, equality and a total order.
template <class Id>
concept entity_id = std::regular<Id> && std::totally_ordered<Id> && requires(const Id id) {
    { id.index() } -> std::convertible_to<std::size_t>;
    { id.generation() } -> std::convertible_to<std::uint64_t>;
    { id.is_null() } -> std::convertible_to<bool>;
};
}
