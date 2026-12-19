export module ibuki:collision;
import std;
import hoshino;
import :core;

export namespace ibuki {
template <entity_id Id> struct neighbor3 {
    Id id;
    std::array<int,3> position;
};

// Candidates come from a bounded radius query. Stable handle ordering gives
// coincident agents opposite directions without consuming the simulation RNG.
template <entity_id Id> [[=hoshino::hot]] inline result<std::array<int,3>> separation(
        neighbor3<Id> self,std::span<neighbor3<Id>> candidates) noexcept {
    if(!self.id.generation() || candidates.size()>std::size_t(std::numeric_limits<int>::max()))
        return std::unexpected(error::invalid_argument);
    if(candidates.size()>1) std::sort(candidates.data(),candidates.data()+candidates.size(),[](const auto& a,const auto& b){
        return a.id.index()<b.id.index();
    });
    std::array<std::int64_t,3> sum{};
    Id previous{};
    for(auto& other:candidates) {
        if(!other.id.generation() || (!previous.is_null() && previous.index()==other.id.index()))
            return std::unexpected(error::invalid_argument);
        previous=other.id;
        if(other.id==self.id) continue;
        if(other.id.index()==self.id.index()) return std::unexpected(error::stale_id);
        std::int64_t distance=0;
        for(unsigned d=0;d<3;++d)
            distance+=std::abs(std::int64_t(self.position[d])-other.position[d]);
        // Q8 inverse Manhattan distance, rounded toward zero outside the influence radius.
        if(!distance) sum[0]+=self.id<other.id ? -256 : 256;
        else for(unsigned d=0;d<3;++d)
            sum[d]+=((self.position[d]>other.position[d])-(self.position[d]<other.position[d]))*(256/(distance+1));
    }
    std::array<int,3> impulse{};
    for(unsigned d=0;d<3;++d)
        impulse[d]=int(std::clamp<std::int64_t>(sum[d],std::numeric_limits<int>::min(),std::numeric_limits<int>::max()));
    return impulse;
}

template <entity_id Id> struct bounds3 {
    Id id;
    std::array<int,3> low,high;
    constexpr bool valid() const noexcept {
        return id.generation() && low[0]<=high[0] && low[1]<=high[1] && low[2]<=high[2];
    }
    constexpr bool overlaps(const bounds3& b) const noexcept {
        for(unsigned i=0;i<3;++i) if(high[i]<b.low[i] || b.high[i]<low[i]) return false;
        return true;
    }
};
template <entity_id Id> struct overlap_pair {
    Id a,b;
    constexpr auto operator<=>(const overlap_pair&) const noexcept = default;
};

// Sweep along X then test exact Y/Z intervals. Output is scratch until success.
template <entity_id Id> [[=hoshino::hot]] inline result<unsigned> overlaps3(std::span<bounds3<Id>> work,
                                                          std::span<overlap_pair<Id>> pairs) noexcept {
    for(auto& box:work) if(!box.valid()) return std::unexpected(error::invalid_argument);
    if(work.size()>1) std::sort(work.data(),work.data()+work.size(),[](auto& a,auto& b){return a.id.index()<b.id.index();});
    for(std::size_t i=1;i<work.size();++i)
        if(work[i-1].id.index()==work[i].id.index()) return std::unexpected(error::already_present);
    if(work.size()>1) std::sort(work.data(),work.data()+work.size(),[](auto& a,auto& b){return a.low[0]<b.low[0];});
    unsigned n=0;
    for(std::size_t i=0;i<work.size();++i) {
        auto& a=work[i];
        for(auto& b:work.subspan(i+1)) {
            if(b.low[0]>a.high[0]) break;
            if(!a.overlaps(b)) continue;
            if(n==pairs.size()) return std::unexpected(error::capacity_exhausted);
            pairs[n++]={std::min(a.id,b.id),std::max(a.id,b.id)};
        }
    }
    if(n>1) std::sort(pairs.data(),pairs.data()+n);
    return n;
}

template <entity_id Id> struct capsule3 {
    Id id;
    std::array<int,3> a,b;
    unsigned radius;
    constexpr bool valid() const noexcept {return id.generation() && radius;}
};
// Shape is bounds3<Id> or capsule3<Id>: anything with `id` and valid().
template<unsigned Ticks,unsigned Slots,unsigned Shapes,class Shape> class hitbox_history {
    using id_type = decltype(Shape::id);
    static_assert(Ticks && Slots && Shapes);
    struct frame { std::uint64_t tick{}; std::array<std::array<Shape,Shapes>,Slots> poses{}; };
    std::array<frame,Ticks> frames_{};
    std::uint64_t latest_{};
    bool started_{};
public:
    static constexpr auto bytes_per_tick=sizeof(frame);
    result<void> record(std::uint64_t tick,std::span<const Shape> poses) noexcept {
        if(started_ && tick<=latest_) return std::unexpected(error::invalid_argument);
        std::array<unsigned,Slots> seen{};
        std::array<std::uint64_t,Slots> generation{};
        for(auto& p:poses) {
            if(!p.valid() || p.id.index()>=Slots || seen[p.id.index()]==Shapes) return std::unexpected(error::invalid_argument);
            auto i=p.id.index();
            if(seen[i] && generation[i]!=p.id.generation()) return std::unexpected(error::stale_id);
            generation[i]=p.id.generation();
            ++seen[i];
        }
        auto& f=frames_[tick%Ticks];
        f={tick};
        seen.fill(0);
        for(auto& p:poses) f.poses[p.id.index()][seen[p.id.index()]++]=p;
        started_=true;
        latest_=tick;
        return {};
    }
    result<Shape> lookup(std::uint64_t tick,id_type current,unsigned shape=0) const noexcept {
        if(shape>=Shapes || !started_ || tick>latest_ || latest_-tick>=Ticks || !current.generation() || current.index()>=Slots)
            return std::unexpected(error::invalid_argument);
        const auto& f=frames_[tick%Ticks];
        auto& p=f.poses[current.index()][shape];
        if(f.tick!=tick || p.id!=current) return std::unexpected(error::stale_id);
        return p;
    }
};
}
