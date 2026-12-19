export module ibuki:flow_field;
import hoshino;
import std;
import :spatial;
import :core;

export namespace ibuki {
enum class FlowTopology { four_way_uniform, four_way_weighted, eight_way_weighted };
enum class FlowError { invalid_goal, blocked_goal, invalid_terrain, invalid_topology, expired, stale_request, not_ready, invalid_index };

namespace flow_detail {
inline constexpr std::array<GridCoord, 8> steps{
    {{0, -1}, {1, 0}, {0, 1}, {-1, 0}, {1, -1}, {1, 1}, {-1, 1}, {-1, -1}}};
constexpr std::uint32_t packed(GridCoord step) noexcept {
    const int scale = step.x && step.y ? 23170 : 32767;
    return std::uint16_t(step.x * scale) | (std::uint32_t(std::uint16_t(step.y * scale)) << 16);
}
struct Scale {
    float inverse, velocity;
};
inline Scale scale(float cell, float speed) noexcept {
    if (!(cell > 0) || !std::isfinite(cell) || !std::isfinite(speed))
        return {};
    const float inv = 1.0f / cell;
    if (!std::isfinite(inv))
        return {};
    return {inv, speed * (1.0f / 32767.0f)};
}

template<int W, int H> inline void sample(const std::uint32_t *grid, Scale s,
                   const float *px, const float *py, float *vx, float *vy, std::size_t n) noexcept {
    using F = std::simd::vec<float, 16>;
    using I = std::simd::vec<int, 16>;
    using U = std::simd::vec<std::uint32_t, 16>;
    for (std::size_t i = 0; i < n; i += 16) {
        const auto count = std::min<std::size_t>(16, n - i);
        const F x = std::simd::partial_load<F>(px+i, count);
        const F y = std::simd::partial_load<F>(py+i, count);
        const F fx = x * s.inverse, fy = y * s.inverse;
        // Reject NaNs, negative subnormals and out-of-range floats before truncation.
        constexpr int exact = 1 << std::numeric_limits<float>::digits;
        auto valid = (x >= 0.f) & (y >= 0.f) & (fx < (W <= exact ? float(W) : 0x1p31f))
                   & (fy < (H <= exact ? float(H) : 0x1p31f)) & F::mask_type(s.inverse > 0);
        const I ix(std::simd::select(valid, fx, F(0.f)));
        const I iy(std::simd::select(valid, fy, F(0.f)));
        if constexpr (W > exact) valid &= ix < W;
        if constexpr (H > exact) valid &= iy < H;
        // Unsigned arithmetic also defines discarded indices for very large grids.
        const I index = std::bit_cast<I>(U(iy) * unsigned(W) + U(ix));
        const U packed = std::simd::gather<U>(grid, index, valid);
        const I dx = std::bit_cast<I>(packed << 16) >> 16;
        const I dy = std::bit_cast<I>(packed) >> 16;
        std::simd::partial_store(F(dx) * s.velocity, vx+i, count);
        std::simd::partial_store(F(dy) * s.velocity, vy+i, count);
    }
}
}

template <std::size_t Width, std::size_t Height> struct FlowFieldGrid {
    static_assert(Width > 0 && Height > 0 && Width <= std::numeric_limits<std::int32_t>::max() / Height,
                  "flow grid exceeds signed gather index");
    static constexpr std::size_t cell_count = Width * Height;
    static constexpr std::uint16_t blocked = std::numeric_limits<std::uint16_t>::max();
    std::array<std::uint16_t, cell_count> terrain = [] noexcept {
        std::array<std::uint16_t, cell_count> costs{};
        costs.fill(1);
        return costs;
    }();
    struct alignas(64) Snapshot {
        std::array<std::uint32_t, cell_count> directions{};
        std::uint64_t generation{};
        bool ready{};
    };
    struct Scratch {
        std::array<std::uint64_t, cell_count> distance;
        std::array<std::uint32_t, cell_count> frontier, position;
        std::array<std::uint8_t, cell_count> direction;
    };
    // Dial's circular frontier. All edge lengths are even. Divide by two
    // for indexing only and retain the public distance units.
    template<unsigned MaxCost> struct Buckets {
        static_assert(MaxCost && MaxCost < blocked);
        std::array<unsigned,707*MaxCost+1> heads;
        std::array<unsigned,cell_count> previous;
    };
    template<unsigned MaxCost>
    [[nodiscard]] constexpr std::expected<void,FlowError> rebuild_bucketed(
        GridCoord goal, FlowTopology topology, std::uint64_t generation, Scratch& s,
        Snapshot& out, Buckets<MaxCost>& buckets) const noexcept {
        for (auto cost:terrain) if(cost!=blocked && cost>MaxCost)
            return rebuild(goal,topology,generation,s,out);
        if(topology==FlowTopology::four_way_uniform) return rebuild(goal,topology,generation,s,out);
        return solve(goal,topology,generation,s,out,&buckets);
    }

    [[nodiscard]] constexpr std::expected<void, FlowError> rebuild(GridCoord goal, FlowTopology topology,
                                                                   std::uint64_t generation, Scratch &s,
                                                                   Snapshot &out) const noexcept {
        return solve<1>(goal,topology,generation,s,out,nullptr);
    }
private:
    template<unsigned Limit>
    constexpr std::expected<void,FlowError> solve(GridCoord goal, FlowTopology topology,
                std::uint64_t generation, Scratch& s, Snapshot& out, Buckets<Limit>* buckets) const noexcept {
        auto inside = [](int x, int y) {
            return x >= 0 && y >= 0 && std::size_t(x) < Width && std::size_t(y) < Height;
        };
        auto index = [](int x, int y) {
            return static_cast<std::uint32_t>(std::size_t(y) * Width + std::size_t(x));
        };
        if (!inside(goal.x, goal.y))
            return std::unexpected(FlowError::invalid_goal);
        if (topology != FlowTopology::four_way_uniform && topology != FlowTopology::four_way_weighted &&
            topology != FlowTopology::eight_way_weighted)
            return std::unexpected(FlowError::invalid_topology);
        const bool uniform = topology == FlowTopology::four_way_uniform;
        const auto root = index(goal.x, goal.y);
        if (terrain[root] == blocked)
            return std::unexpected(FlowError::blocked_goal);
        for (auto t : terrain)
            if (t == 0 || (uniform && t != 1 && t != blocked))
                return std::unexpected(FlowError::invalid_terrain);
        s.distance.fill(std::numeric_limits<std::uint64_t>::max());
        s.direction.fill(255);
        s.position.fill(std::numeric_limits<std::uint32_t>::max());
        std::uint32_t size = 1, head = 0;
        s.distance[root] = 0;
        s.frontier[0] = root;
        s.position[root] = 0;
        auto less = [&](auto a, auto b) {
            return s.distance[a] < s.distance[b] || (s.distance[a] == s.distance[b] && a < b);
        };
        // The weighted search keeps an indexed binary heap in s.frontier/s.position through
        // hoshino's heap algorithms; the same arrays serve as the uniform BFS queue and the Dial
        // bucket links, so the heap cannot own them.
        auto track = [&](std::uint32_t cell, std::size_t at) noexcept { s.position[cell] = std::uint32_t(at); };
        constexpr unsigned none=~0u;
        std::uint64_t cursor=0;
        auto unlink=[&](unsigned i) {
            auto back=buckets->previous[i],next=s.frontier[i];
            if(back==none) buckets->heads[s.position[i]]=next;
            else s.frontier[back]=next;
            if(next!=none) buckets->previous[next]=back;
            s.position[i]=none;
            --size;
        };
        if(buckets){
            buckets->heads.fill(none);
            buckets->heads[0]=root;
            buckets->previous[root]=s.frontier[root]=none;
        }
        while (uniform ? head < size : size > 0) {
            auto to = uniform ? s.frontier[head++] : s.frontier[0];
            if(buckets){
                while(buckets->heads[cursor % buckets->heads.size()]==none) ++cursor;
                to=buckets->heads[cursor % buckets->heads.size()];
                unlink(to);
            } else if (!uniform) {
                (void)hoshino::heap::pop(std::span(s.frontier.data(), size), less, track);
                --size;
                s.position[to] = std::numeric_limits<std::uint32_t>::max();
            }
            const auto x = static_cast<int>(to % Width), y = static_cast<int>(to / Width);
            const unsigned dirs = topology == FlowTopology::eight_way_weighted ? 8 : 4;
            for (unsigned d = 0; d < dirs; ++d) {
                const auto step = flow_detail::steps[d];
                const int px = x - step.x, py = y - step.y;
                if (!inside(px, py))
                    continue;
                const auto from = index(px, py);
                if (terrain[from] == blocked)
                    continue;
                if (d >= 4 && (terrain[index(px, y)] == blocked || terrain[index(x, py)] == blocked))
                    continue;
                const auto alt = s.distance[to] + (d < 4 ? 1000u : 1414u) * terrain[to];
                if (alt == s.distance[from] && d < s.direction[from])
                    s.direction[from] = static_cast<std::uint8_t>(d);
                if (alt >= s.distance[from])
                    continue;
                s.distance[from] = alt;
                s.direction[from] = static_cast<std::uint8_t>(d);
                if (uniform) {
                    s.frontier[size++] = from;
                    continue;
                }
                if(buckets){
                    if(s.position[from]!=none) unlink(from);
                    auto slot=unsigned((alt/2)%buckets->heads.size());
                    auto old=buckets->heads[slot];
                    if(old!=none) buckets->previous[old]=from;
                    s.frontier[from]=old;
                    buckets->previous[from]=none;
                    s.position[from]=slot;
                    buckets->heads[slot]=from;
                    ++size;
                    continue;
                }
                // Indexed decrease-key: s.position tracks each queued cell's heap index.
                auto at = s.position[from];
                if (at == std::numeric_limits<std::uint32_t>::max())
                    at = size++;
                hoshino::heap::sift_up(std::span(s.frontier.data(), size), at, from, less, track);
            }
        }
        for (std::size_t i = 0; i < cell_count; ++i)
            out.directions[i] =
                s.direction[i] == 255 ? 0 : flow_detail::packed(flow_detail::steps[s.direction[i]]);
        out.generation = generation;
        out.ready = true;
        return {};
    }
public:
    // The caller owns and retains both buffers across the tick barrier.
    static constexpr bool publish(const Snapshot *&active, const Snapshot &candidate,
                                  std::uint64_t expected) noexcept {
        if (!candidate.ready || candidate.generation != expected)
            return false;
        active = &candidate;
        return true;
    }
    [[=hoshino::hot]] [[nodiscard]] static ibuki::result<void> sample(const Snapshot &snap, float cell, float speed, std::span<const float> x,
                       std::span<const float> y, std::span<float> vx, std::span<float> vy) noexcept {
        if (x.size() != y.size() || x.size() != vx.size() || x.size() != vy.size())
            return std::unexpected(ibuki::error::invalid_argument);
        const auto s = flow_detail::scale(cell, speed);
        flow_detail::sample<Width, Height>(snap.directions.data(), s, x.data(), y.data(),
                            vx.data(), vy.data(), x.size());
        return {};
    }
};

// Each slot owns its staged terrain. A submission copies only the request
// metadata. The publisher keeps the previous snapshot on a missed deadline.
template<class Grid, unsigned N> class ParallelFields {
public:
    struct counters {
        std::uint64_t queued{}, queue_full{}, late_worker{}, cancellations{}, expired{}, published{}, rejected{};
    };
    static_assert(sizeof(counters)<=64);
    struct request {
        GridCoord goal;
        FlowTopology topology;
        std::uint64_t generation;
        std::uint64_t due;
    };
private:
    struct task {
        Grid grid;
        request input;
        typename Grid::Scratch scratch;
        typename Grid::Snapshot output;
        std::expected<void,FlowError> status;
        [[=hoshino::hot]] void run() noexcept {
            status=grid.rebuild(input.goal,input.topology,input.generation,scratch,output);
        }
    };
    hoshino::async_executor<task,N> pool_;
    struct pending { request input; hoshino::job_handle job; bool active{}, staged{}; };
    hoshino::memory::fixed_array<pending> requests_;
    counters stats_{};
    std::size_t limit_ = N;
    std::optional<std::uint64_t> sealed_;
    ParallelFields() = default;
public:
    // Loader/checkpoint step. The worker owns this immutable terrain until idle.
    ibuki::result<void> stage(unsigned index,const Grid& grid) noexcept {
        if(index>=N || requests_[index].active) return std::unexpected(ibuki::error::invalid_argument);
        pool_.stage(index,[&](task& t) noexcept { t.grid=grid; }) ?? [](auto) { return ibuki::error::queue_full; };
        requests_[index].staged=true;
        return {};
    }
    // Budget in grid cells per due tick. Charge every accepted request,
    // even if a worker eventually does the rebuild off-thread.
    counters statistics() const noexcept { return stats_; }
    static ibuki::result<std::unique_ptr<ParallelFields>> open(unsigned count,
            std::size_t cells_per_tick = std::numeric_limits<std::size_t>::max()) noexcept {
        if (count > 256) return std::unexpected(ibuki::error::invalid_argument);
        std::unique_ptr<ParallelFields> p(new (std::nothrow) ParallelFields);
        if (!p) return std::unexpected(ibuki::error::reserve_failed);
        p->limit_ = cells_per_tick==std::numeric_limits<std::size_t>::max() ? cells_per_tick : cells_per_tick / Grid::cell_count;
        p->requests_ = hoshino::memory::fixed_array<pending>::open(N) ?? [](auto) { return ibuki::error::commit_failed; };
        p->pool_.start(count) ?? [](auto e) { return e == hoshino::job_error::worker_failed ? ibuki::error::worker_failed : ibuki::error::commit_failed; };
        return p;
    }
    [[=hoshino::hot]] ibuki::result<void> submit(unsigned index,const request& r) noexcept {
        if(index>=N || requests_[index].active) return std::unexpected(ibuki::error::invalid_argument);
        if (sealed_ && r.due<=*sealed_) return std::unexpected(ibuki::error::invalid_argument);
        if (limit_ != std::numeric_limits<std::size_t>::max()) {
            unsigned due=0;
            for (unsigned i=0;i<N;++i)
                due += requests_[i].active && requests_[i].input.due==r.due;
            if (due>=limit_) {
                ++stats_.rejected;
                return std::unexpected(ibuki::error::capacity_exhausted);
            }
        }
        auto& p=requests_[index];
        if(!p.staged) return std::unexpected(ibuki::error::invalid_argument);
        auto job = pool_.submit([&](task& t) noexcept { t.input=r; },index);
        if (!job) { ++stats_.queue_full; return std::unexpected(ibuki::error::queue_full); }
        ++stats_.queued;
        p={r,*job,true,true};
        return {};
    }
    // false means no request is due. Errors leave the previous output intact.
    [[=hoshino::hot]] std::expected<bool,FlowError> publish(unsigned index,std::uint64_t tick,
                    typename Grid::Snapshot& out) noexcept {
        if(index>=N) return std::unexpected(FlowError::invalid_index);
        if(!requests_[index].active || requests_[index].input.due>tick) return false;
        auto& p=requests_[index];
        if (!sealed_ || tick>*sealed_) sealed_=tick;
        p.active=false;
        if (p.input.due<tick) {
            ++stats_.expired;
            if (p.job.slot<N) ++stats_.cancellations;
            pool_.cancel(p.job);
            return std::unexpected(FlowError::expired);
        }
        std::expected<void,FlowError> status;
        if(!pool_.poll(p.job,[&](const task& t) noexcept {
                status=t.status;
                if (status && (t.output.generation != p.input.generation || t.input.topology != p.input.topology))
                    status = std::unexpected(FlowError::stale_request);
                if(status) out=t.output;
            })){
            ++stats_.late_worker;
            p.active=true;
            return std::unexpected(FlowError::not_ready);
        }
        if(!status) return std::unexpected(status.error());
        ++stats_.published;
        return true;
    }
    [[=hoshino::hot]] void rewind() noexcept {
        pool_.invalidate();
        sealed_.reset();
        for(unsigned i=0;i<N;++i) {
            stats_.cancellations += requests_[i].active && requests_[i].job.slot<N;
            requests_[i].active=false;
        }
    }
};
}
