export module norma:archive;
import std;
import hoshino;
import :source;
import :binary;
import :error;
import :limits;

export namespace norma {
struct archive_entry {
    size key;
    byte_range stored;
    size logical_size;
    unsigned type{}, flags{};
};
static_assert(sizeof(archive_entry) <= 64 && alignof(archive_entry) <= 64);
using archive_id = hoshino::handle<struct archive_tag>;
struct decoded {
    size consumed, produced;
};
enum class archive_lookup { linear, hashed };
class archive {
    static constexpr unsigned none = ~0u;
    struct item {
        archive_entry entry;
        unsigned name, length, slot, next_label;
    };
    static_assert(sizeof(item) <= 64);
    using index=hoshino::bounded_map<size,unsigned>;
    index keys_,labels_;
    source input_;
    limits limits_;
    unsigned generation_ = detail::generation();
    archive_lookup lookup_;
    std::vector<unsigned> slots_;
    std::vector<item> entries_;
    std::string names_;
    archive(source s, unsigned capacity, limits lim, archive_lookup lookup)
        : input_(std::move(s)), limits_(lim), lookup_(lookup), slots_(capacity,none) {
        entries_.reserve(capacity);
    }
    std::string_view name(const item &i) const { return std::string_view(names_).substr(i.name, i.length); }
    unsigned by_key(size key) const noexcept { return keys_.find_or(key,none); }
    // Label views cannot survive string growth. Store offsets and compare every
    // candidate in the hash run to keep collisions distinct.
    static size label_hash(std::string_view label) noexcept {
        return hoshino::kernels::xx64(label.data(),label.size());
    }
    unsigned by_label(std::string_view label) const noexcept {
        if(!label.empty())
            for(auto i=labels_.find_or(label_hash(label),none);i!=none;i=entries_[i].next_label)
                if(name(entries_[i])==label) return i;
        return none;
    }

  public:
    archive(const archive &) = delete;
    archive &operator=(const archive &) = delete;
    archive(archive &&) = default;
    archive &operator=(archive &&) = default;
    static size required_bytes(unsigned capacity) noexcept {
        if(capacity>(1u<<31)) return ~size{};
        return size(capacity)*(sizeof(unsigned)+sizeof(item))+2*index::required_bytes(capacity);
    }
    static result<archive> create(source s, unsigned capacity, limits lim = {},
                                  archive_lookup lookup = archive_lookup::linear) {
        if (capacity > lim.archive_records || required_bytes(capacity) > lim.metadata)
            return fail(error_code::capacity_exceeded, operation::archive);
        archive a(std::move(s),capacity,lim,lookup);
        if(capacity) {
            auto keys=index::open(capacity),labels=index::open(capacity);
            if(!keys || !labels) return fail(error_code::capacity_exceeded,operation::archive);
            a.keys_=std::move(*keys);
            a.labels_=std::move(*labels);
        }
        return a;
    }
    result<archive_id> insert(unsigned slot, archive_entry e, std::string_view label = {}) {
        if (slot >= slots_.size() || label.contains(char{}))
            return fail(error_code::invalid_argument, operation::archive);
        if (label.size() > limits_.names - names_.size() ||
            required_bytes(unsigned(slots_.size())) + names_.size() + label.size() > limits_.metadata)
            return fail(error_code::capacity_exceeded, operation::archive);
        if (slots_[slot] != none || by_key(e.key) != none || by_label(label) != none)
            return fail(error_code::ambiguous_name, operation::archive, 0, 0, 0, slot);
        const unsigned pos = unsigned(entries_.size());
        if(!keys_.insert(e.key,pos)) return fail(error_code::capacity_exceeded,operation::archive);
        unsigned next=none;
        if(!label.empty()) {
            auto hash=label_hash(label);
            if(auto *head=labels_.find_mut(hash)) next=std::exchange(*head,pos);
            else if(!labels_.insert(hash,pos)) {
                keys_.erase(e.key);
                return fail(error_code::capacity_exceeded,operation::archive);
            }
        }
        entries_.push_back({e,unsigned(names_.size()),unsigned(label.size()),slot,next});
        names_.append(label);
        slots_[slot]=pos;
        return archive_id{slot, generation_};
    }
    result<archive_id> find(size key) const noexcept {
        if (lookup_ == archive_lookup::hashed) {
            if (auto i = by_key(key); i != none)
                return archive_id{entries_[i].slot, generation_};
        } else
            for (auto &i : entries_)
                if (i.entry.key == key)
                    return archive_id{i.slot, generation_};
        return fail(error_code::not_found, operation::archive);
    }
    result<archive_id> find(std::string_view label) const noexcept {
        if (lookup_ == archive_lookup::hashed) {
            if (auto i = by_label(label); i != none)
                return archive_id{entries_[i].slot, generation_};
        } else if (!label.empty())
            for (auto &i : entries_)
                if (name(i) == label)
                    return archive_id{i.slot, generation_};
        return fail(error_code::not_found, operation::archive);
    }
    result<archive_entry> describe(archive_id id) const noexcept {
        if (id.generation != generation_)
            return fail(error_code::stale_handle, operation::archive);
        if (id.slot >= slots_.size() || slots_[id.slot] == none)
            return fail(error_code::not_found, operation::archive);
        auto &e = entries_[slots_[id.slot]].entry;
        if (!e.stored.fits(input_.length()))
            return fail(error_code::invalid_extent, operation::archive, e.stored.begin, input_.length(),
                        e.stored.length, id.slot);
        return e;
    }
    // A title with a dense, disc-indexed directory already has its slot lookup.
    // A trailing directory can also impose a tighter boundary than the source.
    static result<source> open_stored(const source &input,byte_range stored,size boundary) {
        if(!stored.fits(boundary))
            return fail(error_code::invalid_extent,operation::archive,stored.begin,boundary,stored.length);
        return input.subrange(stored);
    }
    result<source> open_stored(archive_id id) const noexcept {
        auto e = describe(id)??;
        return open_stored(input_,e.stored,input_.length());
    }
};
template <class Codec>
result<decoded> decode_into(const source &stored, buffer dst, Codec &&codec, size logical, limits lim = {},
                            bool padding = false) {
    if (logical > lim.expansion)
        return fail(error_code::capacity_exceeded, operation::decode, stored.origin(), lim.expansion, logical);
    if (logical > dst.size())
        return fail(error_code::insufficient_buffer, operation::decode, stored.origin(), logical, dst.size());
    decoded count = codec(stored, dst.first(logical))??;
    if (count.produced != logical || count.consumed > stored.length() ||
        (!padding && count.consumed != stored.length()))
        return fail(error_code::inconsistent_metadata, operation::decode, stored.origin(), logical,
                    count.produced);
    return count;
}
}
