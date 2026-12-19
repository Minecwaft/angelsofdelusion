export module ibuki:spatial;
import std;
import hoshino;
import :core;

export namespace ibuki {
// The spatial hash of a cell (Teschner et al.); 2D cells pass z = 0.
constexpr std::uint32_t cell_hash(std::uint32_t x, std::uint32_t y, std::uint32_t z = 0) noexcept {
    return x * 73856093u ^ y * 19349663u ^ z * 83492791u;
}

// Packed bounded cells. Stable counting sort preserves insertion order per cell.
// Coordinates and radius use integer world units. Origin is the minimum corner.
template<class Id, unsigned Dimensions, std::size_t Capacity, unsigned Width, unsigned Height, unsigned Depth=1>
class PackedGrid {
    static_assert((Dimensions==2 && Depth==1) || Dimensions==3);
    static constexpr std::size_t cells=std::size_t{Width}*Height*Depth;
    static_assert(Width && Height && Depth && cells<0xffffffffu && Capacity<0xffffffffu);
public:
    using point = std::array<std::int32_t, Dimensions>;
    struct [[gnu::size_le(64)]] item { Id id; point position; };
private:
    point origin_{};
    std::uint32_t size_{1},skipped_{};
    std::array<unsigned,cells+1> offsets_{};
    std::array<unsigned,cells> cursor_{};
    std::array<item,Capacity> data_{};
    inline static constexpr unsigned extent[]{Width,Height,Depth};
    static constexpr std::size_t index(unsigned x,unsigned y,unsigned z) {
        return x + Width*(y+Height*z);
    }
public:
    enum class outside { reject, skip };
    unsigned skipped() const noexcept { return skipped_; }
    [[=hoshino::hot]] result<void> rebuild(std::span<const item> rows, point origin, unsigned size,
                                                 outside policy=outside::reject) noexcept {
        if (rows.size()>Capacity) return std::unexpected(error::capacity_exhausted);
        if (!size) return std::unexpected(error::invalid_argument);
        auto cell=[&](point p) noexcept {
            unsigned c[3]{};
            for (unsigned d=0;d<Dimensions;++d) {
                auto x=std::int64_t(p[d])-origin[d];
                if (x<0 || x/size>=extent[d]) return cells;
                c[d]=unsigned(x/size);
            }
            return index(c[0],c[1],c[2]);
        };
        unsigned dropped=0;
        cursor_.fill(0);
        for (auto& r:rows) {
            auto i=cell(r.position);
            if (i==cells) {
                if(policy==outside::reject) return std::unexpected(error::invalid_argument);
                ++dropped;
                continue;
            }
            ++cursor_[i];
        }
        origin_=origin;
        size_=size;
        for (std::size_t i=0;i<cells;++i) {
            offsets_[i+1]=offsets_[i]+cursor_[i];
            cursor_[i]=offsets_[i];
        }
        skipped_=dropped;
        for (auto& r:rows) if(auto i=cell(r.position);i!=cells) data_[cursor_[i]++]=r;
        return {};
    }
    template<class Visit> [[=hoshino::hot]] void radius(point center, unsigned r, Visit visit) const noexcept {
        unsigned lo[3]{},hi[3]{};
        for(unsigned d=0;d<Dimensions;++d){
            auto p=std::int64_t(center[d])-origin_[d];
            if(p+r<0 || (p-r)/size_>=extent[d]) return;
            lo[d]=unsigned(std::max<std::int64_t>(0,p-r)/size_);
            hi[d]=unsigned(std::min<std::int64_t>(extent[d]-1,(p+r)/size_));
        }
        for(unsigned z=lo[2];z<=hi[2];++z)
        for(unsigned y=lo[1];y<=hi[1];++y)
        for(unsigned x=lo[0];x<=hi[0];++x){
            auto k=index(x,y,z);
            for(auto i=offsets_[k];i<offsets_[k+1];++i){
                std::uint64_t left=std::uint64_t{r}*r;
                bool hit=true;
                for(unsigned d=0;d<Dimensions;++d){
                    const auto delta=std::int64_t(data_[i].position[d])-center[d];
                    const auto dist=std::uint64_t(delta)*std::uint64_t(delta);
                    if(dist>left){hit=false;break;}
                    left-=dist;
                }
                if(hit) visit(data_[i].id);
            }
        }
    }
};

template<class Id,unsigned Capacity,unsigned Buckets=1024>
class SpatialHashGrid3D {
    static_assert(Capacity && std::has_single_bit(Buckets));
public:
    using point=std::array<int,3>;
    struct item { Id id; point position; };
private:
    using cell=std::array<std::int64_t,3>;
    struct [[gnu::size_le(64)]] row { item value; unsigned next; };
    static_assert(alignof(row)<=64);
    std::array<row,Capacity> rows_{};
    std::array<unsigned,Buckets> heads_{};
    unsigned count_{},width_{1};
    cell locate(cell p) const noexcept {
        for(auto& n:p) n=n>=0?n/width_:-1-((-1-n)/width_);
        return p;
    }
    static unsigned bucket(cell p) noexcept {
        return cell_hash(unsigned(p[0]), unsigned(p[1]), unsigned(p[2])) & (Buckets-1);
    }
public:
    [[=hoshino::hot]] result<void> rebuild(std::span<const item> rows,unsigned width) noexcept {
        if(!width) return std::unexpected(error::invalid_argument);
        if(rows.size()>Capacity) return std::unexpected(error::capacity_exhausted);
        width_=width;
        count_=0;
        heads_.fill(0);
        for(auto v:rows) {
            auto p=v.position;
            auto& head=heads_[bucket(locate({p[0],p[1],p[2]}))];
            rows_[count_]={v,head};
            head=++count_;
        }
        return {};
    }
    template<class Visit> [[=hoshino::hot]] void radius(point center,unsigned r,Visit visit) const noexcept {
        auto test=[&](const item& v) noexcept {
            auto left=std::uint64_t{r}*r;
            for(unsigned d=0;d<3;++d) {
                auto diff=std::uint64_t(std::int64_t(v.position[d])-center[d]);
                if(diff*diff>left) return;
                left-=diff*diff;
            }
            visit(v.id);
        };
        cell lo{},hi{};
        for(unsigned d=0;d<3;++d) {
            lo[d]=std::int64_t(center[d])-r;
            hi[d]=std::int64_t(center[d])+r;
        }
        lo=locate(lo);
        hi=locate(hi);
        std::uint64_t work=1;
        for(unsigned d=0;d<3;++d) {
            auto side=std::uint64_t(hi[d]-lo[d]+1);
            if(side>std::max(count_,32u)/work) {
                for(unsigned i=0;i<count_;++i) test(rows_[i].value);
                return;
            }
            work*=side;
        }
        for(auto x=lo[0];x<=hi[0];++x)
        for(auto y=lo[1];y<=hi[1];++y)
        for(auto z=lo[2];z<=hi[2];++z) {
            cell key{x,y,z};
            for(auto k=heads_[bucket(key)];k;k=rows_[k-1].next) {
                auto& v=rows_[k-1].value;
                auto p=v.position;
                if(locate({p[0],p[1],p[2]})==key) test(v);
            }
        }
    }
};

struct GridCoord {
    std::int32_t x{};
    std::int32_t y{};

    constexpr bool operator==(const GridCoord&) const noexcept = default;
};

/// Zero-allocation 2D spatial hash grid for proximity and target queries.
/// The columns live in hoshino slabs (their own virtual memory reservations), committed in full by
/// open() at startup, so insert and query never commit or allocate.
template <entity_id Id, std::size_t MaxEntities, std::size_t BucketCount = 4096>
struct alignas(64) SpatialHashGrid {
    static_assert(MaxEntities > 0, "SpatialHashGrid MaxEntities must be positive");
    static_assert(BucketCount > 0 && (BucketCount & (BucketCount - 1u)) == 0u,
                  "SpatialHashGrid BucketCount must be a power of two");

    static constexpr std::size_t bucket_mask = BucketCount - 1u;

    float cell_size{4.0f};
    double exact_inverse{}; // only powers of two can skip division without rounding differently
    static_assert(MaxEntities <= std::numeric_limits<std::int32_t>::max());
    std::uint32_t active_count{0};
    GridCoord min_cell{}, max_cell{}; // valid only while active_count is nonzero

    hoshino::memory::slab<std::int32_t, error> heads{};
    // Linear probing at <= 50% load. Values encode epoch + slot, with
    // older epochs below the current base. Only wrap needs a physical clear.
    static constexpr std::size_t index_size = 2 * MaxEntities;
    hoshino::memory::slab<std::uint32_t, error> handles{};
    std::uint32_t epoch{};
    hoshino::memory::slab<std::int32_t, error> next_slot{};
    hoshino::memory::slab<Id, error> entities{};
    // These fields are read together at each scattered bucket visit.
    struct alignas(16) point { GridCoord cell; float x, y; };
    static_assert(sizeof(point) == 16 && alignof(point) == 16);
    hoshino::memory::slab<point, error> points{};

    static result<SpatialHashGrid> open(float cell_extent = 4.0f) noexcept {
        SpatialHashGrid g;
        if (!(cell_extent > 0.0f) || !std::isfinite(cell_extent))
            return std::unexpected(error::invalid_argument);
        g.cell_size = cell_extent;
        int exponent{};
        if (std::frexp(cell_extent, &exponent) == 0.5f) g.exact_inverse = 1.0 / cell_extent;
        auto column = [](auto& slab, std::size_t n) -> result<void> {
            using T = std::remove_cvref_t<decltype(slab[0])>;
            slab = hoshino::memory::slab<T, error>::open(n)??;
            return slab.ensure(n);
        };
        column(g.heads, BucketCount)??;
        column(g.next_slot, MaxEntities)??;
        column(g.entities, MaxEntities)??;
        column(g.points, MaxEntities)??;
        column(g.handles, index_size)??;
        g.clear();
        return g;
    }

    void clear() noexcept {
        std::ranges::fill(heads.view(BucketCount), -1);
        if (!epoch || epoch > std::numeric_limits<std::uint32_t>::max() - index_size) [[unlikely]] {
            std::ranges::fill(handles.view(index_size), 0u);
            epoch = 1;
        } else epoch += MaxEntities;
        min_cell = max_cell = {};
        active_count = 0u;
    }

    [[nodiscard]] static constexpr std::size_t hash_cell(std::int32_t cx, std::int32_t cy) noexcept {
        return static_cast<std::size_t>(cell_hash(static_cast<std::uint32_t>(cx), static_cast<std::uint32_t>(cy)) & bucket_mask);
    }

    static bool in_range(double scaled) noexcept {
        return scaled >= -2147483648.0 && scaled < 2147483648.0;
    }

    [[=hoshino::hot]] [[nodiscard]] bool insert(Id e, float x, float y) noexcept {
        if (active_count >= MaxEntities || e.is_null()) return false;
        const double inv = exact_inverse;
        double col, row;
        if (inv) {
            col = double(x) * inv;
            row = double(y) * inv;
        } else {
            col = double(x) / cell_size;
            row = double(y) / cell_size;
        }
        if (!in_range(col) || !in_range(row)) return false;
        auto i = e.index() % index_size;
        while (handles[i] >= epoch) {
            if (entities[handles[i] - epoch] == e) return false;
            if (++i == index_size) i = 0;
        }
        const std::uint32_t slot = active_count++;
        handles[i] = epoch + slot;
        const GridCoord cell{static_cast<std::int32_t>(std::floor(col)),
                             static_cast<std::int32_t>(std::floor(row))};
        if (!slot) min_cell = max_cell = cell;
        else {
            min_cell.x = std::min(min_cell.x, cell.x);
            min_cell.y = std::min(min_cell.y, cell.y);
            max_cell.x = std::max(max_cell.x, cell.x);
            max_cell.y = std::max(max_cell.y, cell.y);
        }
        points[slot] = {cell, x, y};
        const std::size_t b = hash_cell(cell.x, cell.y);
        entities[slot] = e;
        next_slot[slot] = heads[b];
        heads[b] = static_cast<std::int32_t>(slot);
        return true;
    }

    template <typename Fn>
    [[=hoshino::hot]] [[gnu::always_inline]] inline result<void> query_radius(float cx, float cy, float radius, Fn&& fn) const noexcept {
        const double inv = exact_inverse;
        auto scale = [inv, extent = cell_size](double v) { return inv ? v * inv : v / extent; };
        if (!std::isfinite(radius) || radius < 0 || !in_range(scale(cx)) || !in_range(scale(cy)))
            return std::unexpected(error::invalid_argument);
        if (!active_count) return {};
        // Intersect in double before narrowing. Even finite float extrema
        // divided by the smallest positive float fit in double.
        const auto left = std::max(double(min_cell.x), std::floor(scale(double(cx) - radius)));
        const auto right = std::min(double(max_cell.x), std::floor(scale(double(cx) + radius)));
        const auto top = std::max(double(min_cell.y), std::floor(scale(double(cy) - radius)));
        const auto bottom = std::min(double(max_cell.y), std::floor(scale(double(cy) + radius)));
        if (left > right || top > bottom) return {};
        const double r2 = double(radius) * radius;
        const auto *rows = points.data();
        const auto *links = next_slot.data();
        const auto *buckets = heads.data();
        auto visit = [&](std::uint32_t i) {
            const double dx = double(rows[i].x) - cx, dy = double(rows[i].y) - cy;
            const double d2 = dx * dx + dy * dy;
            if (d2 <= r2)
                fn(entities[i], rows[i].x, rows[i].y, static_cast<float>(std::min(d2, double(std::numeric_limits<float>::max()))));
        };
        // Opposite signed extremes can still enclose 2^64 sparse cells.
        if ((right - left + 1) * (bottom - top + 1) > MaxEntities) {
            for (std::uint32_t i = 0; i < active_count; ++i) visit(i);
            return {};
        }
        const auto last_x = static_cast<std::int64_t>(right), last_y = static_cast<std::int64_t>(bottom);
        for (auto y = static_cast<std::int64_t>(top); y <= last_y; ++y)
            for (auto x = static_cast<std::int64_t>(left); x <= last_x; ++x) {
                const GridCoord c{static_cast<std::int32_t>(x), static_cast<std::int32_t>(y)};
                const auto key = std::bit_cast<std::uint64_t>(c);
                for (auto slot = buckets[hash_cell(c.x, c.y)]; slot >= 0;) {
                    const auto i = static_cast<unsigned>(slot);
                    slot = links[i];
                    if (std::bit_cast<std::uint64_t>(rows[i].cell) == key) visit(i);
                }
            }
        return {};
    }
};
}
