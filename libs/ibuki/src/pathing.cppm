export module ibuki:pathing;
import std;
import hoshino;
import :spatial;

export namespace ibuki {
enum class PathError : std::uint8_t {
    invalid_bounds = 0,
    start_blocked = 1,
    goal_blocked = 2,
    unreachable = 3,
    output_buffer_too_small = 4,
};

constexpr std::string_view error_label(PathError e) noexcept {
    return hoshino::reflection::enum_name(e);
}

/// Zero-allocation fixed-capacity 2D A* pathfinder operating entirely over flat stack/member arrays.
template <std::size_t Width, std::size_t Height>
struct alignas(64) GridPathfinder {
    static_assert(Width > 0 && Height > 0, "Grid dimensions must be positive");
    // Signed parent indices and g + Manhattan distance must both be representable.
    static_assert(Width <= std::numeric_limits<std::int32_t>::max() / Height);
    static constexpr std::size_t cell_count = Width * Height;
    static constexpr std::size_t closed_words = (cell_count + 63u) / 64u;

    struct HeapEntry {
        std::uint64_t key;
        constexpr HeapEntry(std::uint32_t cost = 0, std::uint32_t cell = 0) noexcept
            : key((std::uint64_t{cost} << 32) | cell) {}
        constexpr std::uint32_t index() const noexcept { return static_cast<std::uint32_t>(key); }
        constexpr std::uint32_t cost() const noexcept { return key >> 32; }
        constexpr bool operator<(HeapEntry b) const noexcept { return key < b.key; }
    };
    static_assert(sizeof(HeapEntry) == 8);

    std::array<std::uint8_t, cell_count> blocked{};
    std::array<std::uint32_t, cell_count> g_cost{};
    std::array<std::int32_t, cell_count> parent{};
    std::array<std::uint64_t, closed_words> closed_bits{};
    // Lazy-deletion open list: stale entries are skipped on pop and compacted away only when the
    // heap fills (at least the expanded cell is closed, so one slot is always freed).
    hoshino::binary_heap<HeapEntry, std::less<>, cell_count> open_heap{};

    constexpr void clear_obstacles() noexcept {
        blocked.fill(0u);
    }

    constexpr void set_blocked(std::int32_t x, std::int32_t y, bool is_blocked = true) noexcept {
        if (x >= 0 && y >= 0 && static_cast<std::size_t>(x) < Width && static_cast<std::size_t>(y) < Height) {
            blocked[static_cast<std::size_t>(y) * Width + static_cast<std::size_t>(x)] = is_blocked ? 1u : 0u;
        }
    }

    [[nodiscard]] constexpr bool is_blocked(std::int32_t x, std::int32_t y) const noexcept {
        if (x < 0 || y < 0 || static_cast<std::size_t>(x) >= Width || static_cast<std::size_t>(y) >= Height) {
            return true;
        }
        return blocked[static_cast<std::size_t>(y) * Width + static_cast<std::size_t>(x)] != 0u;
    }

    [[nodiscard]] constexpr std::expected<std::size_t, PathError>
    find_path(GridCoord start, GridCoord goal, std::span<GridCoord> out_path) noexcept {
        return search<false>(start, goal, out_path, nullptr);
    }

    struct stamps {
        std::array<std::uint32_t, cell_count> seen{}, closed{};
        std::uint32_t generation{};
    };
    [[nodiscard]] constexpr std::expected<std::size_t, PathError>
    find_stamped(GridCoord start, GridCoord goal, std::span<GridCoord> out_path, stamps& scratch) noexcept {
        return search<true>(start, goal, out_path, &scratch);
    }

private:
    template<bool Stamped>
    [[=hoshino::hot]] constexpr std::expected<std::size_t, PathError>
    search(GridCoord start, GridCoord goal, std::span<GridCoord> out_path, stamps* scratch) noexcept {
        if (start.x < 0 || start.y < 0 || static_cast<std::size_t>(start.x) >= Width ||
            static_cast<std::size_t>(start.y) >= Height ||
            goal.x < 0 || goal.y < 0 || static_cast<std::size_t>(goal.x) >= Width ||
            static_cast<std::size_t>(goal.y) >= Height) {
            return std::unexpected(PathError::invalid_bounds);
        }
        if (is_blocked(start.x, start.y)) return std::unexpected(PathError::start_blocked);
        if (is_blocked(goal.x, goal.y)) return std::unexpected(PathError::goal_blocked);

        const std::uint32_t start_idx =
            static_cast<std::uint32_t>(static_cast<std::size_t>(start.y) * Width + static_cast<std::size_t>(start.x));
        const std::uint32_t goal_idx =
            static_cast<std::uint32_t>(static_cast<std::size_t>(goal.y) * Width + static_cast<std::size_t>(goal.x));

        if (start_idx == goal_idx) {
            if (out_path.empty()) return std::unexpected(PathError::output_buffer_too_small);
            out_path[0] = start;
            return std::size_t{1};
        }

        if constexpr (Stamped) {
            if (++scratch->generation == 0) {
                scratch->seen.fill(0);
                scratch->closed.fill(0);
                ++scratch->generation;
            }
            scratch->seen[start_idx] = scratch->generation;
            parent[start_idx] = -1;
        } else {
            closed_bits.fill(0u);
            g_cost.fill(std::numeric_limits<std::uint32_t>::max());
            parent.fill(-1);
        }

        auto manhattan = [&](std::uint32_t idx) constexpr noexcept -> std::uint32_t {
            const std::int32_t cx = static_cast<std::int32_t>(idx % Width);
            const std::int32_t cy = static_cast<std::int32_t>(idx / Width);
            const std::int32_t dx = cx > goal.x ? (cx - goal.x) : (goal.x - cx);
            const std::int32_t dy = cy > goal.y ? (cy - goal.y) : (goal.y - cy);
            return static_cast<std::uint32_t>(dx + dy);
        };

        auto test_bit = [](const std::array<std::uint64_t, closed_words>& arr, std::uint32_t idx) constexpr noexcept {
            return (arr[idx >> 6u] & (std::uint64_t{1} << (idx & 63u))) != 0u;
        };
        auto set_bit = [](std::array<std::uint64_t, closed_words>& arr, std::uint32_t idx) constexpr noexcept {
            arr[idx >> 6u] |= (std::uint64_t{1} << (idx & 63u));
        };

        open_heap.clear();
        auto push_heap = [&](HeapEntry e) constexpr noexcept {
            if (open_heap.full()) [[unlikely]] {
                open_heap.retain([&](HeapEntry item) {
                    if constexpr (Stamped) {
                        if (scratch->closed[item.index()] == scratch->generation) return false;
                    } else if (test_bit(closed_bits, item.index())) return false;
                    return item.cost() == g_cost[item.index()] + manhattan(item.index());
                });
            }
            (void)open_heap.push(e);
        };

        g_cost[start_idx] = 0u;
        push_heap({manhattan(start_idx), start_idx});

        constexpr std::array<std::int32_t, 4> kDx{1, -1, 0, 0};
        constexpr std::array<std::int32_t, 4> kDy{0, 0, 1, -1};

        bool found = false;
        while (!open_heap.empty()) {
            const HeapEntry cur = open_heap.pop();
            if constexpr (Stamped) {
                if (scratch->closed[cur.index()] == scratch->generation) continue;
                scratch->closed[cur.index()] = scratch->generation;
            } else {
                if (test_bit(closed_bits, cur.index())) continue;
                set_bit(closed_bits, cur.index());
            }

            if (cur.index() == goal_idx) {
                found = true;
                break;
            }

            const std::int32_t cx = static_cast<std::int32_t>(cur.index() % Width);
            const std::int32_t cy = static_cast<std::int32_t>(cur.index() / Width);
            const std::uint32_t next_g = g_cost[cur.index()] + 1u;

            for (std::size_t dir = 0u; dir < 4u; ++dir) {
                const std::int32_t nx = cx + kDx[dir];
                const std::int32_t ny = cy + kDy[dir];
                if (static_cast<unsigned>(nx) >= Width || static_cast<unsigned>(ny) >= Height) continue;
                const auto nidx = static_cast<std::uint32_t>(ny * Width + nx);
                if (blocked[nidx]) continue;
                if constexpr (Stamped) {
                    if (scratch->closed[nidx] == scratch->generation) continue;
                    if (scratch->seen[nidx] != scratch->generation) {
                        scratch->seen[nidx] = scratch->generation;
                        g_cost[nidx] = std::numeric_limits<std::uint32_t>::max();
                    }
                } else if (test_bit(closed_bits, nidx)) continue;
                if (next_g < g_cost[nidx]) {
                    // Strict improvements have lower f for this cell.
                    // The cheaper entry closes it before any stale pop.
                    g_cost[nidx] = next_g;
                    parent[nidx] = static_cast<std::int32_t>(cur.index());
                    push_heap({next_g + manhattan(nidx), nidx});
                }
            }
        }

        if (!found) return std::unexpected(PathError::unreachable);

        std::size_t len = 0u;
        for (std::int32_t p = static_cast<std::int32_t>(goal_idx); p >= 0; p = parent[static_cast<std::size_t>(p)]) {
            ++len;
        }
        if (len > out_path.size()) return std::unexpected(PathError::output_buffer_too_small);

        std::size_t write_pos = len;
        for (std::int32_t p = static_cast<std::int32_t>(goal_idx); p >= 0; p = parent[static_cast<std::size_t>(p)]) {
            const std::uint32_t up = static_cast<std::uint32_t>(p);
            out_path[--write_pos] = GridCoord{
                static_cast<std::int32_t>(up % Width),
                static_cast<std::int32_t>(up / Width)
            };
        }
        return len;
    }
};

}
