module;
#include <immintrin.h>
// Kernels use AVX-512 (F, BW, VL), VAES and BMI2 without a fallback: the workspace ISA, which
// hoshino checks.
export module reisa:core;
import std;
import hoshino;

export namespace reisa::detail {
using hoshino::reflection::reject;
using hoshino::reflection::to_u8;
}

export namespace reisa {
// The text reported for an error. Every enumerator of `error` carries one and error_label() is
// generated from them, so an error cannot be added without its text (the sunna/madi.bench pattern).
using hoshino::describe;

enum class error : unsigned char {
    entity_dead [[=describe{"the entity handle is stale or was never valid"}]],
    component_missing [[=describe{"the entity does not have the component"}]],
    already_present [[=describe{"the entity already has the component or relation"}]],
    capacity_exhausted [[=describe{"a fixed-capacity pool or reservation is full"}]],
    worker_failed [[=describe{"worker thread creation failed"}]],
    reserve_failed [[=describe{"the operating system refused to reserve address space"}]],
    commit_failed [[=describe{"the operating system refused to commit memory"}]],
    invalid_argument [[=describe{"an argument is out of range"}]],
    invalid_relation [[=describe{"the relation endpoints are invalid (self-link or dead target)"}]],
    cycle_detected [[=describe{"the relation would create a cycle"}]],
    queue_full [[=describe{"an event stream or command buffer is full"}]],
    scratch_too_small [[=describe{"the caller-provided scratch buffer is too small"}]],
    scratch_overlaps [[=describe{"the scratch buffer overlaps the values being sorted"}]],
    malformed_delta [[=describe{"the delta is truncated, out of range or does not match the world"}]],
    structural_change_during_iteration [[=describe{"a structural change was made while a query is open; use a command buffer"}]],
};

constexpr std::string_view error_label(error e) noexcept {
    return hoshino::enum_description(e, "unknown reisa error");
}

template <class T> using result = hoshino::result<T, error>;

template <class T>
concept fits_cache_line = sizeof(T) <= 64;

inline constexpr std::size_t cache_line = 64;

enum class entity_kind : std::uint8_t { plain = 0, pair = 1, component = 2, pending = 3 };

struct [[=hoshino::packed{8, 8}]] entity {
    std::uint64_t bits = 0;

    static constexpr std::uint32_t max_generation = 0xFFFFFFu;

    static constexpr entity make(std::uint32_t index, std::uint32_t generation,
                                 entity_kind kind = entity_kind::plain) noexcept pre(generation <= max_generation) {
        return {static_cast<std::uint64_t>(index) | (static_cast<std::uint64_t>(generation) << 32) |
                (static_cast<std::uint64_t>(kind) << 56)};
    }
    static constexpr entity null() noexcept { return {}; }

    constexpr std::uint32_t index() const noexcept { return static_cast<std::uint32_t>(bits); }
    constexpr std::uint32_t generation() const noexcept { return static_cast<std::uint32_t>(bits >> 32) & max_generation; }
    constexpr entity_kind kind() const noexcept { return static_cast<entity_kind>(bits >> 56); }
    constexpr bool is_null() const noexcept { return bits == 0; }

    constexpr bool operator==(const entity &) const noexcept = default;
    constexpr auto operator<=>(const entity &) const noexcept = default;
};
static_assert(sizeof(entity) == 8 && std::is_trivially_copyable_v<entity>);
struct entity_parts { std::uint32_t index, generation; };
}

// All eight bits of the kind byte survive a raw copy. Unknown kinds are residual
// states, so a corrupt or foreign handle can never be interpreted as a plain one.
template <> struct std::alternative_traits<reisa::entity> {
    static constexpr std::alternative_info alternatives[]{
        ^^reisa::entity_parts, ^^reisa::entity_parts, ^^reisa::entity_parts, ^^reisa::entity_parts};
    static constexpr bool has_residual_states = true;
    static constexpr reisa::entity_kind index(reisa::entity e) noexcept { return e.kind(); }
    template <reisa::entity_kind, class Self> static constexpr reisa::entity_parts get(Self &&e) noexcept {
        return {e.index(), e.generation()};
    }
};

namespace reisa::detail {
template <int Kind> inline void prefetch_line(const void *p) noexcept {
    __builtin_prefetch(p, Kind, 3);
}
}

namespace reisa {
using reservation = hoshino::memory::reservation<error>;
template<class T> using slab = hoshino::memory::slab<T, error>;
using hoshino::memory::slab_element;
using hoshino::memory::commit_step;
}

export namespace reisa {
template<class T> using startup_array = hoshino::memory::fixed_array<T>;
template<class T> result<startup_array<T>> make_array(std::size_t count) noexcept {
    if (count > std::numeric_limits<std::ptrdiff_t>::max() / sizeof(T))
        return std::unexpected(error::invalid_argument);
    return startup_array<T>::open(count) ?? [](auto) { return error::commit_failed; };
}
}
