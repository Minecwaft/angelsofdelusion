export module hoshino:dense;
import std;
import :result;
#define ANKERL_UNORDERED_DENSE_STD_MODULE 1
// import std carries no macros; UINT64_C is the only one the header uses.
#define UINT64_C(c) c##ULL
#include <ankerl/unordered_dense.h>
#undef UINT64_C

export namespace hoshino {
template <class K> struct dense_hash {
    using is_avalanching = void;
    inline std::uint64_t operator()(const K &k) const noexcept {
        if constexpr (std::is_integral_v<K> || std::is_enum_v<K>)
            return ankerl::unordered_dense::hash<K>{}(k);
        else {
            static_assert(std::has_unique_object_representations_v<K>,
                          "hoshino::dense_hash hashes key bytes: give the key no padding, or pass a hash");
            return ankerl::unordered_dense::detail::wyhash::hash(&k, sizeof k);
        }
    }
};

// The analysis cannot see the no-growth invariant through ankerl's vector, so the mutating
// members carry trusted bounds.
template <class K, class V, class Hash = dense_hash<K>> class bounded_map {
public:
    bounded_map() = default;
    bounded_map(bounded_map&& other) noexcept
        : data_(std::move(other.data_)), capacity_(std::exchange(other.capacity_,0)) {}
    bounded_map& operator=(bounded_map&& other) noexcept {
        if (this != &other) {
            data_ = std::move(other.data_);
            capacity_ = std::exchange(other.capacity_, 0);
        }
        return *this;
    }
    static result<bounded_map> open(std::uint32_t capacity) noexcept {
        bounded_map out;
        if (!capacity || capacity > (1u << 31))
            return std::unexpected(std::make_error_code(std::errc::invalid_argument));
        const auto buckets = buckets_for(capacity);
        const auto bytes = required_bytes(capacity);
        if (bytes == std::numeric_limits<std::size_t>::max())
            return std::unexpected(std::make_error_code(std::errc::value_too_large));
        const auto failed = std::unexpected(std::make_error_code(std::errc::not_enough_memory));
        // The table retains &arena. Co-locate both with the backing bytes so moves
        // transfer one allocation without invalidating the allocator.
        auto *block = new (std::nothrow) std::byte[bytes];
        if (!block) return failed;
        out.data_.reset(std::construct_at(reinterpret_cast<storage *>(block),
                                         block + sizeof(storage), bytes - sizeof(storage), capacity));
        // The pinned sized constructor calls reserve(n). Check the postcondition
        // before publishing a map that can be reached from a noexcept tick.
        const auto& map = out.data_->map;
        if (map.values().capacity() < capacity || map.bucket_count() != buckets ||
            std::size_t(float(map.bucket_count()) * map.max_load_factor()) < capacity) return failed;
        out.capacity_ = capacity;
        return out;
    }

    [[=std::meta::effects::trusted, =std::meta::effects::reads_object]]
    inline const V *find(const K &k) const noexcept {
        if (!capacity_) return nullptr;
        const auto it = data_->map.find(k);
        return it == data_->map.end() ? nullptr : &it->second;
    }
    // The value of k, writable; null when absent.
    [[=std::meta::effects::trusted, =std::meta::effects::reads_object]]
    inline V *find_mut(const K &k) noexcept {
        if (!capacity_) return nullptr;
        const auto it = data_->map.find(k);
        return it == data_->map.end() ? nullptr : &it->second;
    }
    // The value of k, or `absent` when there is none.
    [[=std::meta::effects::trusted, =std::meta::effects::reads_object]]
    inline V find_or(const K &k, V absent) const noexcept {
        if (!capacity_) return absent;
        const auto it = data_->map.find(k);
        return it == data_->map.end() ? absent : it->second;
    }
    // False when the key is present or the map is full.
    [[=std::meta::effects::trusted, =std::meta::effects::modifies_object]]
    inline bool insert(const K &k, const V &v) noexcept {
        if (!capacity_ || data_->map.size() >= capacity_)
            return false;
        return data_->map.try_emplace(k, v).second;
    }
    // False when k is absent. ankerl erases by moving the last entry into the hole: no allocation.
    [[=std::meta::effects::trusted, =std::meta::effects::modifies_object]]
    inline bool erase(const K &k) noexcept { return capacity_ && data_->map.erase(k) != 0; }
    [[=std::meta::effects::trusted, =std::meta::effects::modifies_object]]
    inline void clear() noexcept { if (capacity_) data_->map.clear(); }

    inline std::size_t size() const noexcept { return capacity_ ? data_->map.size() : 0; }
    inline std::size_t capacity() const noexcept { return capacity_; }
    std::size_t storage_bytes() const noexcept {
        return required_bytes(capacity_);
    }
    static std::size_t required_bytes(unsigned count) noexcept {
        if(!count) return 0;
        if(count>(1u<<31)) return std::numeric_limits<std::size_t>::max();
        using bucket=ankerl::unordered_dense::bucket_type::standard;
        // Budget independent alignment for each vector, including over-aligned values.
        const auto overhead = sizeof(storage) + buckets_for(count) * sizeof(bucket)
                            + alignof(bucket) + alignof(value) + 64;
        constexpr auto limit = std::numeric_limits<std::size_t>::max();
        return count > (limit - overhead) / sizeof(value) ? limit : overhead + count * sizeof(value);
    }

private:
    // Match the pinned table's sizing so preallocation covers the load threshold.
    static std::size_t buckets_for(std::size_t count) noexcept {
        std::size_t buckets = 4;
        while (std::size_t(float(buckets) * 0.8f) < count) buckets *= 2;
        return buckets;
    }
    using value = std::pair<K,V>;
    using allocator = std::pmr::polymorphic_allocator<value>;
    struct storage {
        std::pmr::monotonic_buffer_resource arena;
        ankerl::unordered_dense::map<K,V,Hash,std::equal_to<K>,allocator> map;
        storage(std::byte* block, std::size_t bytes, unsigned n) noexcept
            : arena(block, bytes, std::pmr::null_memory_resource()), map(n, allocator{&arena}) {}
    };
    static_assert(alignof(storage) <= alignof(std::max_align_t));
    struct release_storage {
        void operator()(storage *p) const noexcept {
            auto *block = reinterpret_cast<std::byte *>(p);
            std::destroy_at(p);
            delete[] block;
        }
    };
    std::unique_ptr<storage, release_storage> data_;
    std::uint32_t capacity_ = 0;
};
}
