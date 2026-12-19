export module reisa:command;
import std;
import hoshino;
import :core;
import :meta;
import :world;
import :query;

export namespace reisa {
struct order_independent {};

// Single producer per queue. Drain at a phase boundary before snapshotting.
// Both paths visit live marked slots in ascending order, even after reuse.
class dirty_queue {
    slab<entity> marks_;
    slab<std::uint64_t> bits_;
    std::size_t occupied_{};
    unsigned crossover_{};
    dirty_queue() = default;
public:
    static result<dirty_queue> open(std::size_t capacity, unsigned dense_percent = 25) noexcept {
        if (!capacity || capacity > 0xfffffffeu) return std::unexpected(error::invalid_argument);
        dirty_queue q;
        q.crossover_ = std::min(100u, dense_percent);
        q.marks_ = slab<entity>::open(capacity)??;
        q.bits_ = slab<std::uint64_t>::open((capacity + 63) / 64)??;
        q.marks_.ensure(capacity)??;
        q.bits_.ensure(q.bits_.capacity())??;
        return q;
    }
    std::size_t size() const noexcept { return occupied_; }
    template<class W> [[=hoshino::hot]] result<void> mark(const W &w, entity e) noexcept {
        if (e.index() >= marks_.capacity()) return std::unexpected(error::capacity_exhausted);
        if (!w.alive(e)) return std::unexpected(error::entity_dead);
        const auto i=e.index();
        const auto mask=std::uint64_t{1}<<(i%64);
        occupied_ += !(bits_[i/64]&mask);
        bits_[i/64] |= mask;
        marks_[i]=e;
        return {};
    }
    // Write queries stamp every row, so patch tracked components individually even at high occupancy.
    template<class T,class W,class Fn>
    [[=hoshino::hot]] void drain_bulk(W& w, order_independent, Fn update) noexcept {
        if (!occupied_) return;
        constexpr auto info = W::template info_of<T>;
        if constexpr (info.storage == backend_kind::table && info.kind == layout::aos && !info.track_changes) {
            if (occupied_*100 >= marks_.capacity()*crossover_) {
                w.template query<write<T>>().each([&](entity e,T& value) noexcept {
                    const auto i = e.index();
                    if (i < marks_.capacity() && (bits_[i/64] & (std::uint64_t{1} << (i%64))) &&
                        marks_[i] == e) update(value);
                });
                std::ranges::fill(bits_.view(bits_.capacity()),0);
                occupied_=0;
                return;
            }
        }
        for (std::size_t b=0; b<bits_.capacity(); ++b) {
            for (auto bits=std::exchange(bits_[b],0); bits; bits &= bits-1) {
                const auto e=marks_[b*64+std::countr_zero(bits)];
                if (w.alive(e)) (void)w.template patch<T>(e,update);
            }
        }
        occupied_=0;
    }
    template<class W,class Fn> [[=hoshino::hot]] void drain(W& w, Fn visit) noexcept {
        if (!occupied_) return;
        const bool dense = occupied_*100 >= marks_.capacity()*crossover_;
        // Both slabs are fully committed at open. Cache the views across
        // callbacks and skip untouched words without writing them back.
        const auto words = bits_.view(bits_.capacity());
        const auto marks = marks_.view(marks_.capacity());
        for (std::size_t b=0; b<words.size(); ++b) {
            auto bits=words[b];
            if (!bits) continue;
            words[b]=0;
            auto run=[&](unsigned offset) noexcept {
                auto e=marks[b*64+offset];
                if (w.alive(e)) visit(e);
            };
            if (dense) {
                for(unsigned i=0;i<64;++i) if (bits & (std::uint64_t{1}<<i)) run(i);
            } else while (bits) {
                run(std::countr_zero(bits));
                bits &= bits-1;
            }
        }
        occupied_=0;
    }
};

enum class command_op : std::uint8_t { create, destroy, insert, set, remove, spawn };

struct [[=hoshino::packed{24, 8}]] [[gnu::explicit_padding]] command_header {
    std::uint32_t system;
    std::uint32_t order;
    entity target;
    command_op op;
    std::uint16_t component;
    std::uint32_t value_bytes; // unpadded payload size, also determines the next header
};
static_assert(sizeof(command_header) == 24);

struct command_options {
    std::uint32_t workers = 1;
    std::uint32_t bytes_per_worker = 1u << 20;
    std::uint32_t creates_per_worker = 1u << 16;
};

struct apply_stats {
    std::uint32_t applied = 0;
    std::uint32_t failed = 0; // commands whose target was dead or whose world call returned an error
};

template <class W> class command_set;

template <class W> class command_buffer {
public:
    command_buffer() = default;
    command_buffer(command_buffer &&) noexcept = default;
    command_buffer &operator=(command_buffer &&) noexcept = default;

    inline void begin(std::uint32_t system, std::uint32_t order) noexcept {
        system_ = system;
        order_ = order;
    }

    inline void begin_chunk(std::uint32_t order) noexcept { order_=order; }

    // Records one spawn command (mask, then the components in id order); returns the pending handle.
    template <class... Cs> inline result<entity> spawn(const Cs &...cs) noexcept {
        static_assert((W::template entity_component<Cs> && ...), "reisa: resources and events are not entity-keyed");
        static_assert(sizeof(component_mask) % 8 == 0);
        if (creates_ == max_creates_)
            return std::unexpected(error::queue_full);
        const entity pending = entity::make(creates_, worker_, entity_kind::pending);
        if constexpr (sizeof...(Cs) == 0) {
            push(command_op::create, 0, pending, nullptr, 0)??;
        } else {
            static constexpr component_mask mask = [] {
                component_mask m;
                (m.set(W::template id_of<Cs>()), ...);
                return m;
            }();
            static_assert(mask.count() == sizeof...(Cs), "reisa: duplicate component in deferred spawn");
            auto *out = reserve(command_op::spawn, 0, pending, spawn_bytes<Cs...>)??;
            std::memcpy(out, &mask, sizeof mask);
            out += sizeof mask;
            // Sort only the supplied arguments at compile time, then write in schema order.
            static constexpr auto order = [] {
                constexpr std::array ids{W::template id_of<Cs>()...};
                std::array<std::size_t, sizeof...(Cs)> indices{};
                std::iota(indices.begin(), indices.end(), 0uz);
                std::ranges::sort(indices, {}, [&](auto i) { return ids[i]; });
                return indices;
            }();
            template for (constexpr auto i : order) {
                using T = Cs...[i];
                if constexpr (!std::is_empty_v<T>) {
                    std::memcpy(out, &cs...[i], sizeof(T));
                    if constexpr (detail::command_stride<T> != sizeof(T))
                        std::memset(out + sizeof(T), 0, detail::command_stride<T> - sizeof(T));
                    out += detail::command_stride<T>;
                }
            }
        }
        ++creates_;
        return pending;
    }
    // Final-signature rows only. Preflight the complete command stream before
    // writing any pending handles. World failures retain apply's per-row reporting.
    template<class... Cs> [[=hoshino::hot]]
    result<void> spawn_bulk(std::span<entity> pending, std::span<const Cs>... columns) noexcept {
        static_assert(sizeof...(Cs) != 0);
        const auto n = pending.size();
        if (((columns.size() != n) || ...)) return std::unexpected(error::invalid_argument);
        constexpr std::size_t stride = header_bytes + spawn_bytes<Cs...>;
        if (n > max_creates_ - creates_ || n > (capacity_ - used_) / stride)
            return std::unexpected(error::queue_full);
        for (std::size_t i = 0; i < n; ++i) {
            pending[i] = spawn(columns[i]...)??;
        }
        return {};
    }
    inline result<void> destroy(entity e) noexcept { return push(command_op::destroy, 0, e, nullptr, 0); }
    template <class T> inline result<void> insert(entity e, const T &value) noexcept {
        static_assert(W::template entity_component<T>, "reisa: resources and events are not entity-keyed");
        return push(command_op::insert, W::template id_of<T>(), e, &value, detail::command_bytes<T>());
    }
    template <class T> inline result<void> set(entity e, const T &value) noexcept {
        static_assert(W::template entity_component<T>, "reisa: resources and events are not entity-keyed");
        return push(command_op::set, W::template id_of<T>(), e, &value, detail::command_bytes<T>());
    }
    template <class T> inline result<void> remove(entity e) noexcept {
        static_assert(W::template entity_component<T>, "reisa: resources and events are not entity-keyed");
        return push(command_op::remove, W::template id_of<T>(), e, nullptr, 0);
    }
    // Runtime components (:dynamic): the value is the component's bytes (insert: empty
    // means zeroes). The size is checked when the command is applied.
    inline result<void> insert_id(entity e, component_id id, std::span<const std::byte> value = {}) noexcept {
        return push(command_op::insert, id.value, e, value.data(), value.size());
    }
    inline result<void> set_id(entity e, component_id id, std::span<const std::byte> value) noexcept {
        return push(command_op::set, id.value, e, value.data(), value.size());
    }
    inline result<void> remove_id(entity e, component_id id) noexcept { return push(command_op::remove, id.value, e, nullptr, 0); }

    inline std::uint32_t size() const noexcept { return count_; }
    inline std::uint32_t bytes_used() const noexcept { return used_; }

private:
    friend class command_set<W>;
    static constexpr std::uint32_t header_bytes = sizeof(command_header);

    template <class... Cs> static constexpr std::size_t spawn_bytes =
        sizeof(component_mask) + (0uz + ... + detail::command_stride<Cs>);

    inline result<void> open(std::uint32_t worker, const command_options &o) noexcept {
        worker_ = worker;
        capacity_ = o.bytes_per_worker;
        max_creates_ = o.creates_per_worker;
        bytes_ = slab<std::byte>::open(capacity_, worker % 8)??;
        bytes_.ensure(capacity_)??;
        created_ = slab<entity>::open(std::max(1u, max_creates_), 5)??;
        created_.ensure(std::max(1u, max_creates_))??;
        return {};
    }

    inline result<void> push(command_op op, std::uint32_t component, entity target, const void *payload,
                             std::size_t length) noexcept {
        auto *out = reserve(op, component, target, length)??;
        if (length) std::memcpy(out, payload, length);
        return {};
    }

    inline result<std::byte *> reserve(command_op op, std::uint32_t component, entity target,
                                       std::size_t length) noexcept {
        if (component >= max_components) return std::unexpected(error::invalid_argument);
        if (length > std::numeric_limits<std::uint32_t>::max() - header_bytes - 7)
            return std::unexpected(error::queue_full);
        const auto size = static_cast<std::uint32_t>(length);
        const std::uint32_t total = header_bytes + detail::command_aligned(size);
        if (total > capacity_ - used_)
            return std::unexpected(error::queue_full);
        const command_header h{.system = system_, .order = order_, .target = target,
                               .op = op, .component = static_cast<std::uint16_t>(component), .value_bytes = size};
        std::byte *at = bytes_.data() + used_;
        std::memcpy(at, &h, sizeof h);
        ++count_;
        used_ += total;
        return at + header_bytes;
    }

    inline void clear() noexcept {
        used_ = 0;
        count_ = 0;
        creates_ = 0;
    }

    slab<std::byte> bytes_;
    slab<entity> created_;       // pending index -> applied entity
    std::uint32_t worker_ = 0;
    std::uint32_t capacity_ = 0;
    std::uint32_t used_ = 0;
    std::uint32_t count_ = 0;
    std::uint32_t creates_ = 0;
    std::uint32_t max_creates_ = 0;
    std::uint32_t system_ = 0;
    std::uint32_t order_ = 0;
};

template <class W> class command_set {
public:
    command_set() = default;
    command_set(command_set &&) noexcept = default;
    command_set &operator=(command_set &&) noexcept = default;

    inline static result<command_set> open(command_options options = {}) noexcept {
        if (!options.workers || options.workers - 1 > entity::max_generation || options.bytes_per_worker < 64)
            return std::unexpected(error::invalid_argument);
        const std::size_t keys = std::size_t{options.workers} * (options.bytes_per_worker / sizeof(command_header));
        if (keys > std::numeric_limits<std::uint32_t>::max()) return std::unexpected(error::invalid_argument);
        command_set s;
        s.workers_ = options.workers;
        // The only allocation: the buffer objects, made here at open().
        s.buffers_ = make_array<command_buffer<W>>(options.workers)??;
        for (std::uint32_t k = 0; k < options.workers; ++k)
            s.buffers_[k].open(k, options)??;
        s.keys_ = slab<key>::open(keys, 4)??;
        return s;
    }

    inline command_buffer<W> &buffer(std::uint32_t worker) noexcept pre(worker < workers_) { return buffers_[worker]; }
    inline std::uint32_t workers() const noexcept { return workers_; }

    // Applies every recorded command in (system, order, seq) order, then empties the buffers.
    inline result<apply_stats> apply(W &w) noexcept {
        if (w.iterating()) return std::unexpected(error::structural_change_during_iteration);
        std::uint32_t n = 0;
        for (std::uint32_t k = 0; k < workers_; ++k)
            n += buffers_[k].count_;
        if (n == 0)
            return apply_stats{};
        keys_.ensure(n)??;
        key *keys = keys_.data();
        std::uint32_t at = 0;
        for (std::uint32_t k = 0; k < workers_; ++k) {
            const command_buffer<W> &b = buffers_[k];
            std::uint32_t offset = 0;
            for (std::uint32_t c = 0; c < b.count_; ++c) {
                const command_header *h = header_at(k, offset);
                keys[at++] = {h->system, h->order, c, k, offset};
                offset += sizeof(command_header) + detail::command_aligned(h->value_bytes);
            }
        }
        // In place (introsort), so apply never allocates.
        std::sort(keys, keys + n, [](const key &a, const key &b) noexcept {
            return std::tie(a.system, a.order, a.seq, a.buffer) < std::tie(b.system, b.order, b.seq, b.buffer);
        });
        apply_stats stats;
        for (std::uint32_t i = 0; i < n; ++i) {
            if (apply_one(w, keys[i])) {
                ++stats.applied;
            } else {
                ++stats.failed;
                if (w.trace()) {
                    command_header h;
                    std::memcpy(&h, header_at(keys[i].buffer, keys[i].offset), sizeof h);
                    w.trace().on_trace({trace_kind::command_failed, h.component, resolve(h.target),
                                        static_cast<std::uint64_t>(h.op)});
                }
            }
        }
        for (std::uint32_t k = 0; k < workers_; ++k)
            buffers_[k].clear();
        return stats;
    }

private:
    struct key {
        std::uint32_t system, order, seq, buffer, offset;
    };

    inline const command_header *header_at(std::uint32_t buffer, std::uint32_t offset) const noexcept {
        return reinterpret_cast<const command_header *>(buffers_[buffer].bytes_.data() + offset);
    }

    // A pending handle's applied entity (null if its create failed); other handles unchanged.
    inline entity resolve(entity e) const noexcept {
        return match (e) -> entity {
            case {.pending: [auto i, auto b]} =>
                b < workers_ && i < buffers_[b].creates_ ? buffers_[b].created_.data()[i] : entity::null();
            case _ => e;
        };
    }

    inline bool apply_one(W &w, const key &k) noexcept {
        command_header h;
        std::memcpy(&h, header_at(k.buffer, k.offset), sizeof h);
        const std::byte *payload = buffers_[k.buffer].bytes_.data() + k.offset + sizeof(command_header);
        if (h.op == command_op::create || h.op == command_op::spawn) {
            component_mask which;
            if (h.op == command_op::spawn)
                std::memcpy(&which, payload, sizeof which);
            auto e = h.op == command_op::create ? w.create() : w.spawn_packed(which, payload + sizeof which);
            buffers_[k.buffer].created_.data()[h.target.index()] = e ? *e : entity::null();
            return e.has_value();
        }
        const entity target = resolve(h.target);
        if (target.is_null())
            return false;
        if (h.op == command_op::destroy)
            return w.destroy(target).has_value();
        if (h.component >= W::component_count) { // a runtime id
            const component_id id{h.component};
            const std::span<const std::byte> value(payload, h.value_bytes);
            return match (h.op) -> bool {
                case command_op::insert => w.dynamic().insert(target, id, value).has_value();
                case command_op::set => w.dynamic().write(target, id, value).has_value();
                case command_op::remove => w.dynamic().remove(target, id).has_value();
                case command_op::create => false;
                case command_op::destroy => false;
                case command_op::spawn => false;
            };
        }
        template for (constexpr auto type : W::component_types) {
            using T = [:type:];
            if constexpr (W::template entity_component<T>) {
                if (h.component == W::template id_of<T>()) {
                    if (h.op == command_op::remove) return w.template remove<T>(target).has_value();
                    // An ID-based command can name a static component. Never read beyond its own record.
                    if (h.value_bytes != detail::command_bytes<T>()) return false;
                    T value{};
                    if constexpr (!std::is_empty_v<T>) std::memcpy(&value, payload, sizeof(T));
                    return h.op == command_op::insert ? w.insert(target, value).has_value()
                                                       : w.set(target, value).has_value();
                }
            }
        }
        return false;
    }

    startup_array<command_buffer<W>> buffers_;
    slab<key> keys_;
    std::uint32_t workers_ = 0;
};
}
