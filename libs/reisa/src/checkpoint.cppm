export module reisa.persistence;
import std;
import hoshino;
import hoshino.settings;
import reisa;

export namespace reisa {
// Cold durable records with their own schema share the same atomic file publisher.
using hoshino::win32::publish_file;
using hoshino::win32::read_file;
using entity_uid=std::uint64_t;
// Local, loader-owned arrays. A dropped allocation releases its reservation.
// Keep handles out of authoritative components, snapshots and network data.
template<class T,unsigned Slots> class cold_pool {
    static_assert(Slots && std::is_trivially_copyable_v<T>);
public:
    using handle = hoshino::handle<cold_pool>;
private:
    hoshino::slot_pool<startup_array<T>, cold_pool, Slots> slots_;
public:
    result<handle> store(std::span<const T> data) noexcept {
        if(data.empty()) return std::unexpected(error::invalid_argument);
        auto contents=make_array<T>(data.size())??;
        std::memcpy(contents.get(),data.data(),data.size_bytes());
        if (case {auto id} = slots_.emplace(std::move(contents))) return id;
        return std::unexpected(error::capacity_exhausted);
    }
    result<std::span<const T>> resolve(handle id) const noexcept {
        auto s=slots_.get(id);
        if(!s) return std::unexpected(error::invalid_argument);
        return std::span<const T>(s->get(),s->size());
    }
    result<void> release(handle id) noexcept {
        if(!slots_.erase(id)) return std::unexpected(error::invalid_argument);
        return {};
    }
};

// One reversible change per record. Titles decide what constitutes a move.
// A failed inverse remains available to retry after correcting the precondition.
template<class Delta> class undo_log {
    static_assert(std::is_trivially_copyable_v<Delta>);
    startup_array<Delta> records_;
    unsigned size_{},capacity_{};
public:
    static result<undo_log> open(unsigned capacity) noexcept {
        undo_log log;
        log.records_=make_array<Delta>(capacity)??;
        log.capacity_=capacity;
        return log;
    }
    unsigned size() const noexcept { return size_; }
    result<void> record(const Delta& change) noexcept {
        if(size_==capacity_) return std::unexpected(error::capacity_exhausted);
        records_[size_++]=change;
        return {};
    }
    template<class Apply> result<void> undo(Apply apply) noexcept {
        if(!size_) return std::unexpected(error::invalid_argument);
        apply(std::as_const(records_[size_-1]))??;
        --size_;
        return {};
    }
};

struct pool_range {
    std::uint32_t first{},count{};
    template<class T> result<std::span<T>> resolve(std::span<T> pool) const noexcept {
        if(first>pool.size() || count>pool.size()-first) return std::unexpected(error::invalid_argument);
        return pool.subspan(first,count);
    }
};

namespace detail {
// hoshino::settings rows: no bool (invalid bit patterns) and no live entity handles.
consteval bool durable_field(std::meta::info type) {
    return !hoshino::wire_check(type,{.require_marker=false,.forbidden=^^entity});
}

}

// Checkpoint records must be padding-free and little-endian.
template<class T,unsigned Capacity,unsigned Version> class sector_image {
    static_assert(std::same_as<decltype(T::uid),entity_uid> && std::same_as<decltype(T::parent_uid),entity_uid>);
    static_assert(Capacity && Version && !std::is_empty_v<T>);
    static_assert(component_info_v<T>.size==sizeof(T) && detail::durable_field(^^T));
    using record=hoshino::settings<T,Version>;
    static_assert(Version<=0xffff);
    // envelope<"RSEC", Version> around {record bytes, count, rng} and the records.
    using frame=hoshino::envelope<0x43455352u,std::uint16_t(Version)>;
    using fields=std::array<std::uint64_t,3>;
    using storage=hoshino::memory::fixed_array<T>;
    storage rows_;
    unsigned count_{};
    std::uint64_t rng_{};
    static storage allocate() noexcept { return storage(Capacity); }
    unsigned index(entity_uid uid) const noexcept {
        auto begin=rows_.get(),end=begin+count_;
        auto it=std::lower_bound(begin,end,uid,[](const T& r,entity_uid u){return r.uid<u;});
        return it==end || it->uid!=uid ? count_ : unsigned(it-begin);
    }
    // Sorts the first `count` rows by UID and checks IDs and parent links, then owns them.
    static result<sector_image> adopt(storage block,unsigned count,std::uint64_t rng) noexcept {
        sector_image image;
        image.rows_=std::move(block);
        image.rng_=rng;
        image.count_=count;
        auto* rows=image.rows_.get();
        std::sort(rows,rows+count,[](const T& a,const T& b){return a.uid<b.uid;});
        for(unsigned i=0;i<count;++i) {
            if(!rows[i].uid || (i && rows[i].uid==rows[i-1].uid)) return std::unexpected(error::invalid_argument);
        }
        // Each edge is followed at most twice, even for a long chain.
        std::array<unsigned char,Capacity> color{};
        for(unsigned i=0;i<count;++i) {
            unsigned j=i;
            while(!color[j]) {
                color[j]=1;
                if(!rows[j].parent_uid) break;
                j=image.index(rows[j].parent_uid);
                if(j==count) return std::unexpected(error::invalid_relation);
                if(color[j]==1) return std::unexpected(error::cycle_detected);
            }
            for(j=i;color[j]==1;) {
                color[j]=2;
                if(!rows[j].parent_uid) break;
                j=image.index(rows[j].parent_uid);
            }
        }
        return image;
    }
public:
    static constexpr auto max_bytes=frame::size_for(sizeof(fields)+Capacity*record::bytes);
    auto rng() const noexcept { return rng_; }
    std::span<const T> rows() const noexcept { return {rows_.get(),count_}; }
    static result<sector_image> stage(std::span<const T> records,std::uint64_t rng) noexcept {
        if(records.size()>Capacity) return std::unexpected(error::capacity_exhausted);
        auto block=allocate();
        if(!block) return std::unexpected(error::commit_failed);
        std::copy(records.begin(),records.end(),block.get());
        return adopt(std::move(block),unsigned(records.size()),rng);
    }
    // Move a closed set of UIDs between staged zones. Neither image changes
    // until both sets of parent links, IDs and capacities have been validated.
    result<void> handoff(sector_image& destination,std::span<const entity_uid> ids) noexcept {
        if(this==&destination || ids.empty() || !std::is_sorted(ids.begin(),ids.end()) ||
           std::adjacent_find(ids.begin(),ids.end())!=ids.end()) return std::unexpected(error::invalid_argument);
        if(ids.size()>Capacity-destination.count_) return std::unexpected(error::capacity_exhausted);
        auto retained=allocate(),arriving=allocate();
        if(!retained || !arriving) return std::unexpected(error::commit_failed);
        unsigned keep=0,add=destination.count_;
        std::copy(destination.rows().begin(),destination.rows().end(),arriving.get());
        for(const auto& row:rows()) {
            if(std::binary_search(ids.begin(),ids.end(),row.uid)) arriving[add++]=row;
            else retained[keep++]=row;
        }
        if(add-destination.count_!=ids.size()) return std::unexpected(error::invalid_argument);
        auto source=adopt(std::move(retained),keep,rng_)??;
        auto target=adopt(std::move(arriving),add,destination.rng_)??;
        *this=std::move(source);
        destination=std::move(target);
        return {};
    }
    result<std::size_t> encode(std::span<std::byte> dst) const noexcept {
        const auto size=frame::size_for(sizeof(fields)+count_*record::bytes);
        if(dst.size()<size) return std::unexpected(error::scratch_too_small);
        hoshino::byte_writer<> w(frame::payload_of(dst.first(size)));
        (void)w.put(fields{record::bytes,count_,rng_});
        for(const auto& row:rows()) (void)w.put_bytes(record::save(row));
        frame::seal(dst.first(size));
        return size;
    }
    static result<sector_image> decode(std::span<const std::byte> src) noexcept {
        const auto bad=std::unexpected(error::invalid_argument);
        auto opened=frame::open(src);
        if(!opened || opened->version!=Version) return bad;
        hoshino::byte_reader<> r(opened->payload);
        const auto f=r.take<fields>().value_or(fields{});
        return load(f,r.rest());
    }
private:
    static result<sector_image> load(const fields& f,std::span<const std::byte> src) noexcept {
        const auto [width,count,rng]=f;
        if(count>Capacity || width<12 || src.size()%width || src.size()/width!=count)
            return std::unexpected(error::invalid_argument);
        auto records=allocate();
        if(!records) return std::unexpected(error::commit_failed);
        for(unsigned i=0;i<count;++i) {
            auto row=record::load(src.first(width));
            if(!row) return std::unexpected(error::invalid_argument);
            records[i]=*row;
            src=src.subspan(width);
        }
        return adopt(std::move(records),unsigned(count),rng);
    }
public:

    // Loader thread only. The old file survives a failed encode or publication.
    hoshino::result<void> publish(const std::filesystem::path& path,std::span<std::byte> scratch) const noexcept {
        auto n=encode(scratch);
        if(!n) return std::unexpected(std::make_error_code(std::errc::no_buffer_space));
        return publish_file(path,scratch.first(*n));
    }
    static hoshino::result<sector_image> read(const std::filesystem::path& path,std::span<std::byte> scratch) noexcept {
        auto n=read_file(path,scratch)??;
        auto image=decode(scratch.first(n));
        if(!image) return std::unexpected(std::make_error_code(std::errc::illegal_byte_sequence));
        return std::move(*image);
    }
    template<class W> struct sector {
        W world;
        std::uint64_t epoch,rng;
        std::array<entity_uid,Capacity> ids{};
        std::array<entity,Capacity> handles{};
        unsigned count{};
        entity resolve(entity_uid uid,std::uint64_t expected_epoch) const noexcept {
            auto it=std::lower_bound(ids.begin(),ids.begin()+count,uid);
            if(epoch!=expected_epoch || it==ids.begin()+count || *it!=uid) return {};
            auto e=handles[it-ids.begin()];
            return world.alive(e) ? e : entity::null();
        }
    };
    template<class W,class Spawn,class Link>
    result<sector<W>> prepare(world_options options,std::uint64_t epoch,Spawn spawn,Link link) const noexcept {
        auto opened=W::open(options)??;
        if(count_>opened.capacity()) return std::unexpected(error::capacity_exhausted);
        sector<W> next{std::move(opened),epoch,rng_};
        for(auto& row:rows()) {
            next.ids[next.count]=row.uid;
            next.handles[next.count]=spawn(next.world,row)??;
            ++next.count;
        }
        for(unsigned i=0;i<count_;++i) if(auto parent=rows_[i].parent_uid)
            link(next.world,next.handles[i],next.handles[index(parent)])??;
        return next;
    }
};
}
