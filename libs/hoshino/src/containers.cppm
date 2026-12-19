export module hoshino:containers;
import std;
import :effects;
import :result;
import :memory;

export namespace hoshino {
template<unsigned N> struct bitset {
    static_assert(N > 0);
    std::array<std::uint64_t, (N - 1) / 64 + 1> words{};
    constexpr bool test(unsigned i) const noexcept pre<audit>(i < N) { return (words[i / 64] >> (i % 64)) & 1; }
    constexpr void set(unsigned i, bool on = true) noexcept pre<audit>(i < N) {
        auto &w = words[i / 64];
        const auto b = std::uint64_t{1} << (i % 64);
        w = on ? w | b : w & ~b;
    }
    constexpr void clear(unsigned i) noexcept { set(i, false); }
    constexpr void reset(unsigned i) noexcept { clear(i); }
    constexpr void clear() noexcept { words = {}; }
    constexpr bool any() const noexcept {
        std::uint64_t bits{};
        for (auto w : words) bits |= w;
        return bits != 0;
    }
    constexpr explicit operator bool() const noexcept { return any(); }
    constexpr unsigned count() const noexcept {
        unsigned n{};
        for (auto w : words) n += std::popcount(w);
        return n;
    }
    template<class Fn> constexpr void for_each(Fn &&fn) const noexcept(noexcept(fn(0u))) {
        for (unsigned i = 0; i < words.size(); ++i)
            for (auto w = words[i]; w; w &= w - 1) fn(64 * i + unsigned(std::countr_zero(w)));
    }
    constexpr bitset operator~() const noexcept {
        auto out = *this;
        for (auto &w : out.words) w = ~w;
        if constexpr (N % 64) out.words.back() &= (std::uint64_t{1} << (N % 64)) - 1;
        return out;
    }
    constexpr bitset operator&(bitset other) const noexcept {
        for (unsigned i = 0; i < words.size(); ++i) other.words[i] &= words[i];
        return other;
    }
    constexpr bitset operator|(bitset other) const noexcept {
        for (unsigned i = 0; i < words.size(); ++i) other.words[i] |= words[i];
        return other;
    }
    constexpr bitset operator^(bitset other) const noexcept {
        for (unsigned i = 0; i < words.size(); ++i) other.words[i] ^= words[i];
        return other;
    }
    constexpr bool operator==(std::uint64_t low) const noexcept { return *this == bitset{{low}}; }
    inline constexpr bool covers(const bitset &required) const noexcept {
        bool ok = true;
        for (std::size_t w = 0; w < words.size(); ++w)
            ok &= (words[w] & required.words[w]) == required.words[w];
        return ok;
    }
    inline constexpr bool intersects(const bitset &other) const noexcept {
        std::uint64_t any = 0;
        for (std::size_t w = 0; w < words.size(); ++w)
            any |= words[w] & other.words[w];
        return any != 0;
    }
    inline constexpr bool operator==(const bitset &) const noexcept = default;
};

// Single writer, single reader. Only the owner touches its cached remote index.
// A release publishes a batch or returns slots after the last read.
template <class T, unsigned N> class spsc {
    static_assert(N > 0 && N <= (1u << 31) && std::is_trivially_copyable_v<T> &&
                  std::atomic<std::uint64_t>::is_always_lock_free);
    struct alignas(64) endpoint {
        std::atomic<std::uint64_t> index{};
        std::uint64_t cached{};
    };
    // Rounded storage keeps wrapping cursors correct even for odd logical capacities.
    static constexpr unsigned storage = std::bit_ceil(N);
    T entries[storage]{};
    endpoint producer, consumer;

  public:
    std::uint64_t sequence() const noexcept { return producer.index.load(std::memory_order_relaxed); }
    std::uint64_t consumed() const noexcept { return consumer.index.load(std::memory_order_relaxed); }
    unsigned available() const noexcept {
        auto tail = consumer.index.load(std::memory_order_acquire);
        return unsigned(std::min<std::uint64_t>(N, producer.index.load(std::memory_order_acquire) - tail));
    }
    [[=hoshino::hot]] bool push(std::span<const T> items, unsigned reserve = 0) noexcept {
        if (reserve > N || items.size() > N - reserve)
            return false;
        auto pos = sequence();
        auto limit = N - reserve - items.size();
        if (pos - producer.cached > limit) {
            producer.cached = consumer.index.load(std::memory_order_acquire);
            if (pos - producer.cached > limit)
                return false;
        }
        for (auto &item : items)
            entries[pos++ & (storage - 1)] = item;
        producer.index.store(pos, std::memory_order_release);
        return true;
    }
    bool push_one(const T &item) noexcept { return push(std::span(&item, 1)); }
    [[=hoshino::hot]] bool peek(T &item, unsigned ahead = 0) noexcept {
        auto pos = consumed();
        if (consumer.cached - pos > N || consumer.cached - pos <= ahead) {
            consumer.cached = producer.index.load(std::memory_order_acquire);
            if (consumer.cached - pos <= ahead)
                return false;
        }
        item = entries[(pos + ahead) & (storage - 1)];
        return true;
    }
    void drop(unsigned count = 1) noexcept pre(count <= available()) { consumer.index.store(consumed() + count, std::memory_order_release); }
    bool pop(T &item) noexcept {
        if (!peek(item))
            return false;
        drop();
        return true;
    }

  private:
    static void produce(spsc &q) noexcept { q.push_one(T{}); }
    static void consume(spsc &q) noexcept { T item{}; q.pop(item); }

  public:
    static consteval bool check_handoff() {
        return shared_access(^^produce, ^^consume, {^^endpoint::index, ^^spsc::entries},
                             {^^spsc::producer}, {^^spsc::consumer});
    }
};
static_assert(spsc<unsigned, 3>::check_handoff());

template<std::unsigned_integral T> constexpr T next_generation(T prior) noexcept {
    const T next = T(prior + 1);
    return next ? next : T{1};
}

template<class Tag, std::unsigned_integral Index = std::uint32_t, std::unsigned_integral Generation = Index>
struct handle {
    using tag = Tag;
    using index_type = Index;
    using generation_type = Generation;
    Index slot{};
    Generation generation{};
    constexpr explicit operator bool() const noexcept { return generation != 0; }
    constexpr bool operator==(const handle &) const noexcept = default;
    constexpr auto operator<=>(const handle &) const noexcept = default;
    // The handle the same slot carries after its record is released.
    constexpr handle next() const noexcept { return {slot, next_generation(generation)}; }
};

template<class T, class Tag = T, std::size_t N = std::dynamic_extent> class slot_pool;

namespace detail {
template<class T> struct pool_entry {
    std::optional<T> value;
    std::uint32_t generation{1};
};
}

template<class T, class Tag, std::size_t N> class slot_pool {
    static_assert(N > 0 && N <= std::numeric_limits<std::uint32_t>::max());
    std::array<detail::pool_entry<T>, N> entries{};
    bitset<unsigned(N)> live{};
    std::uint32_t count{};
public:
    using handle = hoshino::handle<Tag>;
    using value_type = T;
    static constexpr std::size_t capacity() noexcept { return N; }
    constexpr std::size_t size() const noexcept { return count; }
    constexpr bool empty() const noexcept { return !count; }
    constexpr bool full() const noexcept { return count == N; }
    template<class... Args>
    constexpr std::optional<handle> emplace(Args &&...args) noexcept(std::is_nothrow_constructible_v<T, Args...>) {
        for (std::size_t w = 0; w < live.words.size(); ++w) {
            const auto bit = unsigned(std::countr_one(live.words[w]));
            const auto i = unsigned(64 * w) + bit;
            if (bit == 64 || i >= N) continue;
            auto &e = entries[i];
            e.value.emplace(std::forward<Args>(args)...);
            live.set(i);
            ++count;
            return handle{i, e.generation};
        }
        return {};
    }
    constexpr auto get(this auto &self, handle id) noexcept {
        using ptr = decltype(std::addressof(*self.entries[0].value));
        if (id.slot >= N) return ptr{};
        auto &e = self.entries[id.slot];
        return e.generation == id.generation && e.value ? std::addressof(*e.value) : ptr{};
    }
    constexpr bool contains(handle id) const noexcept { return get(id) != nullptr; }
    constexpr handle at_slot(std::uint32_t slot) const noexcept {
        return slot < N && entries[slot].value ? handle{slot, entries[slot].generation} : handle{};
    }
    constexpr bool erase(handle id) noexcept {
        if (!get(id)) return false;
        auto &e = entries[id.slot];
        e.value.reset();
        e.generation = next_generation(e.generation);
        live.clear(id.slot);
        --count;
        return true;
    }
    constexpr void clear() noexcept {
        live.for_each([&](unsigned i) { (void)erase(handle{i, entries[i].generation}); });
    }
    // Visits live records in slot order.
    template<class Fn> constexpr void for_each(this auto &self, Fn &&fn) {
        self.live.for_each([&](unsigned i) { fn(handle{i, self.entries[i].generation}, *self.entries[i].value); });
    }
};

template<class T, class Tag> class slot_pool<T, Tag, std::dynamic_extent> {
    // Default construction must not fail in practice (chrono durations are not declared noexcept);
    // a throwing constructor terminates inside the noexcept pool operations.
    static_assert(std::is_default_constructible_v<T> && std::is_nothrow_destructible_v<T>);
    static constexpr std::uint32_t free_slot = ~0u;
    struct meta {
        std::uint32_t generation = 1, dense_at = free_slot;
    };
    memory::fixed_array<T> values;
    memory::fixed_array<meta> metas;
    memory::fixed_array<std::uint32_t> free_stack, dense;
    std::uint32_t free_count{}, count{};
public:
    using handle = hoshino::handle<Tag>;
    using value_type = T;
    slot_pool() = default;
    // Reserves `capacity` records up front; slot 0 is handed out first.
    static result<slot_pool> open(std::size_t capacity) noexcept {
        if (capacity >= free_slot)
            return std::unexpected(std::make_error_code(std::errc::value_too_large));
        slot_pool out;
        memory::allocation_status status;
        out.values = memory::fixed_array<T>(capacity, &status);
        if (status.failed) return std::unexpected(std::make_error_code(std::errc::not_enough_memory));
        out.metas = memory::fixed_array<meta>::open(capacity)??;
        out.free_stack = memory::fixed_array<std::uint32_t>::open(capacity)??;
        out.dense = memory::fixed_array<std::uint32_t>::open(capacity)??;
        out.free_count = std::uint32_t(capacity);
        for (std::uint32_t i = 0; i < capacity; ++i) out.free_stack[i] = std::uint32_t(capacity - 1 - i);
        return out;
    }
    std::size_t capacity() const noexcept { return values.size(); }
    std::size_t size() const noexcept { return count; }
    bool empty() const noexcept { return !count; }
    bool full() const noexcept { return !free_count; }
    template<class... Args>
        requires std::is_constructible_v<T, Args...>
    std::optional<handle> emplace(Args &&...args) noexcept {
        if (!free_count) return {};
        const auto i = free_stack[--free_count];
        std::destroy_at(&values[i]);
        std::construct_at(&values[i], std::forward<Args>(args)...);
        metas[i].dense_at = count;
        dense[count++] = i;
        return handle{i, metas[i].generation};
    }
    bool live(std::uint32_t slot) const noexcept { return slot < values.size() && metas[slot].dense_at != free_slot; }
    auto get(this auto &self, handle id) noexcept {
        using ptr = decltype(&self.values[0]);
        return self.live(id.slot) && self.metas[id.slot].generation == id.generation ? &self.values[id.slot] : ptr{};
    }
    bool contains(handle id) const noexcept { return get(id) != nullptr; }
    handle at_slot(std::uint32_t slot) const noexcept { return live(slot) ? handle{slot, metas[slot].generation} : handle{}; }
    // The record at a raw slot index, live or free (a free slot reads as T{}).
    auto &operator[](this auto &self, std::uint32_t slot) noexcept pre(slot < self.capacity()) { return self.values[slot]; }
    // Live slots in dense order. Erasing swaps the last live slot into the erased position, so a
    // loop that erases while walking this span from the back visits every slot once.
    std::span<const std::uint32_t> live_slots() const noexcept { return {dense.data(), count}; }
    // Two-phase creation for owners that build the value only after a native call succeeds:
    // the slot the next emplace() fills.
    std::optional<std::uint32_t> next_free() const noexcept {
        return free_count ? std::optional(free_stack[free_count - 1]) : std::nullopt;
    }
    // Invalidates `id` at once but keeps its slot and value out of circulation until recycle()
    // (deferred reuse, e.g. after the GPU retires the resource).
    bool retire(handle id) noexcept {
        if (!get(id)) return false;
        auto &m = metas[id.slot];
        m.generation = next_generation(m.generation);
        const auto moved = dense[--count];
        dense[m.dense_at] = moved;
        metas[moved].dense_at = m.dense_at;
        m.dense_at = free_slot;
        return true;
    }
    // Resets a retired slot to T{} and returns it to the free stack.
    void recycle(std::uint32_t slot) noexcept pre(slot < capacity() && !live(slot)) {
        std::destroy_at(&values[slot]);
        std::construct_at(&values[slot]);
        free_stack[free_count++] = slot;
    }
    bool erase(handle id) noexcept {
        if (!retire(id)) return false;
        recycle(id.slot);
        return true;
    }
    void clear() noexcept {
        while (count) (void)erase(at_slot(dense[count - 1]));
    }
    // Visits live records in dense order (insertion order, perturbed by swap-removal).
    template<class Fn> void for_each(this auto &self, Fn &&fn) {
        for (std::uint32_t k = 0; k < self.count; ++k) {
            const auto i = self.dense[k];
            fn(handle{i, self.metas[i].generation}, self.values[i]);
        }
    }
};

template<std::unsigned_integral Seq> constexpr auto seq_diff(Seq a, Seq b) noexcept {
    return std::make_signed_t<Seq>(Seq(a - b));
}
template<std::unsigned_integral Seq> constexpr bool seq_gt(Seq a, Seq b) noexcept { return seq_diff(a,b) > 0; }
template<std::unsigned_integral Seq> constexpr bool seq_ge(Seq a, Seq b) noexcept { return seq_diff(a,b) >= 0; }
enum class window_anchor : std::uint8_t {
    newest, // a history of the Bits sequences before the newest one seen (replay filters, ack bits)
    base,   // the Bits sequences from the oldest one not yet completed (reliable send and receive)
};
enum class window_verdict : std::uint8_t {
    fresh,     // not seen and inside the window
    duplicate, // already marked
    stale,     // older than the window can tell (newest anchor only)
    beyond,    // past the window's far edge (base anchor only)
};
template<std::size_t Bits, window_anchor Anchor = window_anchor::newest, std::unsigned_integral Seq = std::uint32_t>
class sliding_window;

// Newest-anchored: bit i of words() is `newest - 1 - i`, the layout acknowledgement headers carry.
// Bits need not fill the last word; history past Bits is never consulted.
template<std::size_t Bits, std::unsigned_integral Seq> class sliding_window<Bits, window_anchor::newest, Seq> {
    static_assert(Bits != std::dynamic_extent && Bits > 0);
    std::array<std::uint64_t, (Bits + 63) / 64> bits{};
    Seq latest{};
    bool any{};
public:
    static constexpr std::size_t width = Bits;
    constexpr void reset() noexcept { *this = {}; }
    constexpr bool started() const noexcept { return any; }
    constexpr Seq newest() const noexcept { return latest; }
    constexpr const std::array<std::uint64_t, (Bits + 63) / 64> &words() const noexcept { return bits; }
    constexpr window_verdict classify(Seq seq) const noexcept {
        if (!any || seq_gt(seq, latest)) return window_verdict::fresh;
        const Seq d = Seq(latest - seq);
        if (!d) return window_verdict::duplicate;
        if (d > Bits) return window_verdict::stale;
        return (bits[(d - 1) / 64] >> ((d - 1) % 64)) & 1 ? window_verdict::duplicate : window_verdict::fresh;
    }
    // Records `seq`; older-than-window sequences are ignored. Returns whether it was fresh.
    [[=hoshino::hot]] constexpr bool mark(Seq seq) noexcept {
        if (!any) {
            any = true;
            latest = seq;
            return true;
        }
        if (seq_gt(seq, latest)) {
            const auto shift = std::uint64_t(Seq(seq - latest));
            const std::uint64_t words_moved = shift / 64;
            const unsigned bits_moved = unsigned(shift % 64);
            for (std::size_t i = bits.size(); i--;) {
                std::uint64_t value = i >= words_moved ? bits[i - words_moved] << bits_moved : 0;
                if (bits_moved && i > words_moved) value |= bits[i - words_moved - 1] >> (64 - bits_moved);
                bits[i] = value;
            }
            if constexpr (Bits % 64) bits.back() &= (std::uint64_t{1} << (Bits % 64)) - 1;
            if (shift <= Bits) bits[(shift - 1) / 64] |= std::uint64_t{1} << ((shift - 1) % 64);
            latest = seq;
            return true;
        }
        const Seq d = Seq(latest - seq);
        if (!d || d > Bits) return false;
        auto &word = bits[(d - 1) / 64];
        const auto bit = std::uint64_t{1} << ((d - 1) % 64);
        const bool fresh = !(word & bit);
        word |= bit;
        return fresh;
    }
};

// Base-anchored: a ring of Bits flags from base(). Marking the base slides it past every
// consecutive marked sequence. Bits must be a power of two; std::dynamic_extent sizes the ring at
// open() (rounded up to a power of two).
template<std::size_t Bits, std::unsigned_integral Seq> class sliding_window<Bits, window_anchor::base, Seq> {
    static_assert(Bits == std::dynamic_extent || std::has_single_bit(Bits));
    static constexpr bool dynamic = Bits == std::dynamic_extent;
    using storage = std::conditional_t<dynamic, memory::fixed_array<std::uint64_t>, std::array<std::uint64_t, dynamic ? 1 : (Bits + 63) / 64>>;
    storage ring{};
    Seq mask = dynamic ? 0 : Seq(Bits - 1), first{};
    constexpr bool test(Seq s) const noexcept { return (ring[(s & mask) / 64] >> ((s & mask) % 64)) & 1; }
    constexpr void put(Seq s, bool on) noexcept {
        auto &w = ring[(s & mask) / 64];
        const auto b = std::uint64_t{1} << ((s & mask) % 64);
        w = on ? w | b : w & ~b;
    }
public:
    sliding_window() = default;
    static result<sliding_window> open(std::size_t width) noexcept requires dynamic {
        const auto n = std::bit_ceil(std::max<std::size_t>(width, 1));
        if (n - 1 > std::numeric_limits<Seq>::max()) return std::unexpected(std::make_error_code(std::errc::value_too_large));
        sliding_window out;
        out.ring = memory::fixed_array<std::uint64_t>::open((n + 63) / 64)??;
        out.mask = Seq(n - 1);
        return out;
    }
    constexpr std::size_t width() const noexcept { return std::size_t(mask) + 1; }
    constexpr Seq base() const noexcept { return first; }
    constexpr void reset() noexcept {
        std::ranges::fill(ring, 0u);
        first = 0;
    }
    constexpr window_verdict classify(Seq seq) const noexcept {
        if (seq_gt(first, seq)) return window_verdict::duplicate;
        if (Seq(seq - first) > mask) return window_verdict::beyond;
        return test(seq) ? window_verdict::duplicate : window_verdict::fresh;
    }
    // Precondition: classify(seq) == fresh, or seq is inside [base, limit) for a sender.
    [[=hoshino::hot]] constexpr void mark(Seq seq, Seq limit) noexcept {
        put(seq, true);
        while (first != limit && test(first)) {
            put(first, false);
            ++first;
        }
    }
    constexpr void mark(Seq seq) noexcept { mark(seq, Seq(first + mask + 1)); }
};

namespace heap {
struct untracked {
    template<class T> constexpr void operator()(const T &, std::size_t) const noexcept {}
};
template<class T, class Less, class Place = untracked>
constexpr void sift_up(std::span<T> h, std::size_t at, T value, Less &&less, Place &&place = {}) noexcept {
    while (at) {
        const auto parent = (at - 1) / 2;
        if (!less(value, h[parent])) break;
        h[at] = h[parent];
        place(h[at], at);
        at = parent;
    }
    h[at] = value;
    place(value, at);
}
template<class T, class Less, class Place = untracked>
constexpr void sift_down(std::span<T> h, std::size_t at, T value, Less &&less, Place &&place = {}) noexcept {
    const auto n = h.size();
    while (at < n / 2) {
        auto child = 2 * at + 1;
        if (child + 1 < n && less(h[child + 1], h[child])) ++child;
        if (!less(h[child], value)) break;
        h[at] = h[child];
        place(h[at], at);
        at = child;
    }
    h[at] = value;
    place(value, at);
}
template<class T, class Less, class Place = untracked>
constexpr T pop(std::span<T> h, Less &&less, Place &&place = {}) noexcept pre(!h.empty()) {
    const T top = h[0];
    if (h.size() > 1) sift_down(h.first(h.size() - 1), 0, h.back(), less, place);
    return top;
}
}

struct heap_index_none {};
template<class T, class Less = std::less<>, std::size_t N = std::dynamic_extent, bool Indexed = false>
class binary_heap {
    static constexpr bool dynamic = N == std::dynamic_extent;
    static constexpr std::uint32_t absent = ~0u;
    template<class U> using store = std::conditional_t<dynamic, memory::fixed_array<U>, std::array<U, dynamic ? 1 : N>>;
    store<T> items{};
    [[no_unique_address]] std::conditional_t<Indexed, store<std::uint32_t>, heap_index_none> position{};
    std::size_t count{};
    [[no_unique_address]] Less less{};
    constexpr auto tracker() noexcept {
        if constexpr (Indexed) return [this](T key, std::size_t at) noexcept { position[std::size_t(key)] = std::uint32_t(at); };
        else return heap::untracked{};
    }
public:
    static_assert(!Indexed || std::unsigned_integral<T>);
    constexpr binary_heap() noexcept requires(!dynamic) {
        if constexpr (Indexed) position.fill(absent);
    }
    constexpr explicit binary_heap(Less order) noexcept requires(!dynamic) : less(std::move(order)) {
        if constexpr (Indexed) position.fill(absent);
    }
    binary_heap() noexcept requires dynamic = default;
    static result<binary_heap> open(std::size_t capacity, Less order = {}) noexcept requires dynamic {
        binary_heap out;
        out.less = std::move(order);
        out.items = memory::fixed_array<T>::open(capacity)??;
        if constexpr (Indexed) {
            out.position = memory::fixed_array<std::uint32_t>::open(capacity)??;
            std::ranges::fill(out.position, absent);
        }
        return out;
    }
    constexpr std::size_t capacity() const noexcept { return items.size(); }
    constexpr std::size_t size() const noexcept { return count; }
    constexpr bool empty() const noexcept { return !count; }
    constexpr bool full() const noexcept { return count == items.size(); }
    constexpr const T &top() const noexcept pre(count > 0) { return items[0]; }
    constexpr std::span<const T> contents() const noexcept { return {items.data(), count}; }
    constexpr Less &order() noexcept { return less; }
    constexpr void clear() noexcept {
        if constexpr (Indexed) for (std::size_t i = 0; i < count; ++i) position[std::size_t(items[i])] = absent;
        count = 0;
    }
    [[=hoshino::hot]] constexpr bool push(T value) noexcept {
        if (count == items.size()) return false;
        heap::sift_up(std::span(items.data(), count + 1), count, value, less, tracker());
        ++count;
        return true;
    }
    [[=hoshino::hot]] constexpr T pop() noexcept pre(count > 0) {
        const T top = heap::pop(std::span(items.data(), count), less, tracker());
        --count;
        if constexpr (Indexed) position[std::size_t(top)] = absent;
        return top;
    }
    constexpr bool contains(T key) const noexcept requires Indexed { return position[std::size_t(key)] != absent; }
    // Inserts `key`, or restores order after its priority decreased.
    [[=hoshino::hot]] constexpr bool push_or_decrease(T key) noexcept requires Indexed {
        const auto at = position[std::size_t(key)];
        if (at == absent) return push(key);
        heap::sift_up(std::span(items.data(), count), at, key, less, tracker());
        return true;
    }
    // Keeps the elements `keep` accepts and restores heap order (lazy-deletion compaction).
    template<class Keep> constexpr void retain(Keep &&keep) noexcept requires(!Indexed) {
        std::size_t kept = 0;
        for (std::size_t i = 0; i < count; ++i)
            if (keep(items[i])) items[kept++] = items[i];
        count = kept;
        for (std::size_t i = count / 2; i--;) heap::sift_down(std::span(items.data(), count), i, items[i], less);
    }
};
}
