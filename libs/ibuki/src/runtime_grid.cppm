export module ibuki:runtime_grid;
import std;
import :core;
import hoshino;

export namespace ibuki {
// IDs are row-major within a floor. Clearance is baked by the level
// publisher. Zero blocks all classes. A portal links two adjacent surfaces.
class runtime_grid {
    static constexpr unsigned none=~0u;
    struct cell { unsigned clearance{1},portal{none}; };
    hoshino::memory::fixed_array<cell> cells_;
    unsigned width_{},plane_{},size_{};
    std::uint64_t revision_{1};
    runtime_grid()=default;
public:
    struct edit { unsigned id,clearance; };
    struct visit { unsigned queue{},next{},distance{},index{}; };
    struct route { unsigned length,visited; std::uint64_t revision; };
    static ibuki::result<runtime_grid> open(unsigned width,unsigned height,unsigned floors,unsigned budget) noexcept {
        if(!width || !height || !floors || width>budget/height || width*height>budget/floors)
            return std::unexpected(ibuki::error::invalid_argument);
        runtime_grid grid;
        grid.width_=width;
        grid.plane_=width*height;
        grid.size_=grid.plane_*floors;
        if(grid.size_==none) return std::unexpected(ibuki::error::capacity_exhausted);
        grid.cells_=hoshino::memory::fixed_array<cell>::open(grid.size_) ?? [](auto) { return ibuki::error::commit_failed; };
        return grid;
    }
    unsigned size() const noexcept { return size_; }
    auto revision() const noexcept { return revision_; }
    ibuki::result<void> publish(std::span<const edit> edits,std::uint64_t expected,unsigned tick,unsigned deadline) noexcept {
        if(expected!=revision_ || tick>deadline) return std::unexpected(ibuki::error::invalid_argument);
        unsigned previous=none;
        for(auto e:edits) {
            if(e.id>=size_ || (previous!=none && previous>=e.id)) return std::unexpected(ibuki::error::invalid_argument);
            previous=e.id;
        }
        for(auto e:edits) cells_[e.id].clearance=e.clearance;
        ++revision_;
        return {};
    }
    ibuki::result<void> connect(unsigned a,unsigned b) noexcept {
        if(a>=size_ || b>=size_ || a==b || cells_[a].portal!=none || cells_[b].portal!=none)
            return std::unexpected(ibuki::error::invalid_argument);
        cells_[a].portal=b;
        cells_[b].portal=a;
        ++revision_;
        return {};
    }
    // The live queue doubles as a sparse set. Old indices are harmless because
    // membership requires the reverse lookup to match within the current prefix.
    [[=hoshino::hot]] ibuki::result<route> find(unsigned start,unsigned goal,unsigned radius_class,
            std::span<visit> scratch,std::span<unsigned> path) const noexcept {
        if(start>=size_ || goal>=size_ || !radius_class) return std::unexpected(ibuki::error::invalid_argument);
        if(scratch.size()<size_) return std::unexpected(ibuki::error::scratch_too_small);
        if(cells_[goal].clearance<radius_class) return route{0,0,revision_};
        unsigned used=1;
        scratch[0].queue=goal;
        auto seen=[&](unsigned id) noexcept {
            auto pos=scratch[id].index;
            return pos<used && scratch[pos].queue==id;
        };
        scratch[goal].index=0;
        scratch[goal].next=goal;
        scratch[goal].distance=0;
        for(unsigned i=0;i<used && !seen(start);++i) {
            auto id=scratch[i].queue;
            auto add=[&](unsigned n) noexcept {
                if(seen(n) || cells_[n].clearance<radius_class) return;
                scratch[n].index=used;
                scratch[n].next=id;
                scratch[n].distance=scratch[id].distance+1;
                scratch[used++].queue=n;
            };
            auto local=id%plane_;
            if(local>=width_) add(id-width_);
            if(id%width_) add(id-1);
            if(id%width_+1<width_) add(id+1);
            if(local<plane_-width_) add(id+width_);
            if(cells_[id].portal!=none) add(cells_[id].portal);
        }
        if(!seen(start)) return route{0,used,revision_};
        auto length=scratch[start].distance+1;
        if(length>path.size()) return std::unexpected(ibuki::error::scratch_too_small);
        for(unsigned i=0;i<length;++i) {
            path[i]=start;
            start=scratch[start].next;
        }
        return route{length,used,revision_};
    }
};
}
