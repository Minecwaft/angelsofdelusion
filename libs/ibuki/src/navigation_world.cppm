export module ibuki.nav;
import hoshino;
import std;
import ibuki;
export import :mesh;

export namespace ibuki {
using obstacle_id = hoshino::handle<struct obstacle_tag>;
using platform_id = hoshino::handle<struct platform_tag>;
struct nav_revision {
    std::uint64_t topology{},obstacles{},platforms{};
    bool operator==(const nav_revision&) const=default;
};
enum class footprint { box,oriented,cylinder };
struct obstacle {
    nav_mesh::point center,half;
    footprint shape{};
    float yaw{};
    unsigned short blocked=65535;
    std::uint64_t until=~0ull;
};
struct platform_pose {
    nav_mesh::point origin;
    float yaw{};
    unsigned dock{}; // zero while in transit
    nav_mesh::point world(nav_mesh::point local) const noexcept {
        auto c=std::cos(yaw),s=std::sin(yaw);
        return {origin[0]+c*local[0]-s*local[2],origin[1]+local[1],origin[2]+s*local[0]+c*local[2]};
    }
};
enum class ride_step { wait,board,ride,disembark,replan };
template<unsigned N> class platforms {
    hoshino::slot_pool<platform_pose,platform_tag,N> slots_;
    std::uint64_t revision_{};
    static bool valid(platform_pose value) noexcept {
        for(auto x:value.origin) if(!std::isfinite(x)) return false;
        return std::isfinite(value.yaw);
    }
public:
    auto revision() const noexcept {return revision_;}
    const platform_pose* get(platform_id id) const noexcept {
        return slots_.get(id);
    }
    ibuki::result<platform_id> insert(platform_pose p) noexcept {
        if(!valid(p)) return std::unexpected(ibuki::error::invalid_argument);
        auto id = slots_.emplace(p);
        if(!id) return std::unexpected(ibuki::error::capacity_exhausted);
        ++revision_;
        return *id;
    }
    ibuki::result<void> move(platform_id id,platform_pose p) noexcept {
        auto pose=slots_.get(id);
        if(!pose || !valid(p)) return std::unexpected(ibuki::error::invalid_argument);
        *pose=p;
        ++revision_;
        return {};
    }
    ibuki::result<void> remove(platform_id id) noexcept {
        if(!slots_.erase(id)) return std::unexpected(ibuki::error::invalid_argument);
        ++revision_;
        return {};
    }
    ride_step next(platform_id id,unsigned from,unsigned to,bool aboard) const noexcept {
        auto p=get(id);
        if(!p || !from || !to || from==to) return ride_step::replan;
        if(aboard) return p->dock==to?ride_step::disembark:ride_step::ride;
        return p->dock==from?ride_step::board:ride_step::wait;
    }
};

// Publish replacement meshes only at the worker barrier.
template<unsigned Tiles,unsigned Obstacles,unsigned Workers=4> class nav_world {
    static_assert(Workers>0);
    using point=nav_mesh::point;
    struct generation {
        std::optional<nav_mesh> mesh;
        std::bitset<Tiles> dirty{},rebuild{};
        std::atomic<unsigned> readers{};
        nav_revision revision{};
        std::array<std::optional<nav_mesh::nav_query>,Workers> queries{};
        std::array<std::atomic<bool>,Workers> busy{};
        ibuki::result<void> bind() noexcept {
            for(auto& q:queries) {
                if(q) q->bind(*mesh)??;
                else q.emplace(mesh->worker()??);
            }
            return {};
        }
    };
    hoshino::slot_pool<obstacle,obstacle_id::tag,Obstacles> objects_; // lowest free slot first
    std::array<nav_mesh::tile,Tiles> tiles_{};
    std::array<unsigned,Tiles> by_x_{};
    std::array<generation,2> copies_{};
    // Workers read it in acquire() while the owner flips it in publish(); see acquire().
    std::atomic<unsigned> active_{};
    unsigned width_{},max_polys_{};
    float scale_{};
    point origin_{};
    nav_revision requested_{1,0,0};
    bool ready_{};
    static bool overlaps(const obstacle& o,point lo,point hi) noexcept {
        if(hi[1]<o.center[1]-o.half[1] || lo[1]>o.center[1]+o.half[1]) return false;
        auto dx=(hi[0]+lo[0])*0.5f-o.center[0],dz=(hi[2]+lo[2])*0.5f-o.center[2];
        auto x=(hi[0]-lo[0])*0.5f,z=(hi[2]-lo[2])*0.5f;
        if(o.shape==footprint::cylinder) {
            auto a=std::max(0.f,std::abs(dx)-x),b=std::max(0.f,std::abs(dz)-z);
            return a*a+b*b<=o.half[0]*o.half[0];
        }
        float angle=o.shape==footprint::box?0.f:o.yaw;
        auto c=std::cos(angle),s=std::sin(angle),a=std::abs(c),b=std::abs(s);
        return std::abs(dx)<=x+a*o.half[0]+b*o.half[2] && std::abs(dz)<=z+b*o.half[0]+a*o.half[2] &&
            std::abs(dx*c+dz*s)<=o.half[0]+a*x+b*z && std::abs(dz*c-dx*s)<=o.half[2]+b*x+a*z;
    }
    static bool valid(const obstacle& o) noexcept {
        if(!o.blocked || !std::isfinite(o.yaw) || o.shape>footprint::cylinder) return false;
        for(unsigned i=0;i<3;++i) if(!std::isfinite(o.center[i]) || !std::isfinite(o.half[i]) || o.half[i]<0) return false;
        return true;
    }
    // The owner thread is the only writer of active_.
    unsigned active() const noexcept {return active_.load(std::memory_order_relaxed);}
    point base(const nav_mesh::tile& t) const noexcept {
        return {origin_[0]+float(t.x)*(width_*scale_),origin_[1],origin_[2]+float(t.z)*(width_*scale_)};
    }
    void dirty(const obstacle& o) noexcept {
        ready_=false;
        // Sweep only intersecting X strips. The second axis and shape test
        // narrow the strip to affected tile coordinates.
        const float extent=o.shape==footprint::oriented?o.half[0]+o.half[2]:o.half[0];
        auto it=std::lower_bound(by_x_.begin(),by_x_.end(),o.center[0]-extent,
            [&](unsigned i,float left){return base(tiles_[i])[0]+width_*scale_<left;});
        for(;it!=by_x_.end();++it) {
            auto i=*it;
            auto lo=base(tiles_[i]),hi=lo;
            if(lo[0]>o.center[0]+extent) break;
            hi[0]+=width_*scale_;hi[2]+=width_*scale_;
            lo[1]=-std::numeric_limits<float>::max();hi[1]=std::numeric_limits<float>::max();
            if(overlaps(o,lo,hi)) for(auto& g:copies_) g.dirty.set(i);
        }
    }
    bool live(obstacle_id id) const noexcept { return objects_.contains(id); }
    ibuki::result<void> mask(nav_mesh& mesh,const nav_mesh::tile& t) noexcept {
        auto b=base(t);
        unsigned face=0;
        for(auto tri:t.faces) {
            point lo{},hi{};
            for(unsigned d=0;d<3;++d) {
                auto coord=[&](unsigned v){return b[d]+scale_*t.xyz[3*v+d];};
                lo[d]=std::min({coord(tri.a),coord(tri.b),coord(tri.c)});
                hi[d]=std::max({coord(tri.a),coord(tri.b),coord(tri.c)});
            }
            auto classes=tri.classes;
            objects_.for_each([&](obstacle_id,const obstacle& o){ if(overlaps(o,lo,hi)) classes&=~o.blocked; });
            mesh.set_classes(t.x,t.z,face++,classes)??;
        }
        return {};
    }
public:
    nav_world()=default;
    nav_world(const nav_world&)=delete;
    // Tile spans must remain immutable and alive through the final stage using them.
    // max_polys: the polygon budget of every tile, replacements included (nav_mesh::open).
    ibuki::result<void> open(std::array<nav_mesh::tile,Tiles> tiles,point origin,unsigned width,float cell,
                             unsigned max_polys=0) noexcept {
        if(copies_[0].mesh) return std::unexpected(ibuki::error::invalid_argument);
        auto a=nav_mesh::open(tiles,origin,width,cell,max_polys)??;
        auto b=nav_mesh::open(tiles,origin,width,cell,max_polys)??;
        tiles_=tiles;origin_=origin;width_=width;scale_=cell;
        for(unsigned i=0;i<Tiles;++i) by_x_[i]=i;
        std::sort(by_x_.begin(),by_x_.end(),[&](unsigned a,unsigned b){
            return std::pair{tiles_[a].x,tiles_[a].z}<std::pair{tiles_[b].x,tiles_[b].z};
        });
        copies_[0].mesh.emplace(std::move(a));copies_[1].mesh.emplace(std::move(b));
        max_polys_=copies_[0].mesh->max_polys();
        for(auto& g:copies_) if(auto bound=g.bind(); !bound) {
            for(auto& c:copies_) c.mesh.reset();
            return bound;
        }
        copies_[0].revision=copies_[1].revision=requested_;
        return {};
    }
    nav_revision revision() const noexcept {return copies_[active()].revision;}
    ibuki::result<obstacle_id> insert(obstacle o) noexcept {
        if(!copies_[active()].mesh || !valid(o)) return std::unexpected(ibuki::error::invalid_argument);
        auto id=objects_.emplace(o);
        if(!id) return std::unexpected(ibuki::error::capacity_exhausted);
        dirty(o);++requested_.obstacles;
        return *id;
    }
    ibuki::result<void> move(obstacle_id id,obstacle o) noexcept {
        if(!live(id) || !valid(o)) return std::unexpected(ibuki::error::invalid_argument);
        auto& value=*objects_.get(id);
        dirty(value);value=o;dirty(o);++requested_.obstacles;
        return {};
    }
    ibuki::result<void> remove(obstacle_id id) noexcept {
        if(!live(id)) return std::unexpected(ibuki::error::invalid_argument);
        dirty(*objects_.get(id));(void)objects_.erase(id);++requested_.obstacles;
        return {};
    }
    void expire(std::uint64_t tick) noexcept {
        objects_.for_each([&](obstacle_id id,const obstacle& o){ if(o.until<=tick) (void)remove(id); });
    }
    ibuki::result<void> replace(unsigned index,nav_mesh::tile tile) noexcept {
        if(!copies_[active()].mesh || index>=Tiles || tiles_[index].x!=tile.x || tiles_[index].z!=tile.z)
            return std::unexpected(ibuki::error::invalid_argument);
        // Over the budget the mesh was opened with: refuse here rather than fail in stage().
        if(tile.faces.size()+tile.links.size()>max_polys_) return std::unexpected(ibuki::error::capacity_exhausted);
        tiles_[index]=tile;
        for(auto& g:copies_) {g.dirty.set(index);g.rebuild.set(index);}
        ready_=false;++requested_.topology;
        return {};
    }
    ibuki::result<unsigned> stage(std::uint64_t platforms=0) noexcept {
        ready_=false;
        auto& g=copies_[1-active()];
        if(g.readers.load() || !copies_[active()].mesh) return std::unexpected(ibuki::error::invalid_argument);
        if(!g.mesh) {
            auto recovered=nav_mesh::open(tiles_,origin_,width_,scale_,max_polys_)??;
            g.mesh.emplace(std::move(recovered));g.dirty.set();g.rebuild.reset();
            if(auto bound=g.bind(); !bound) {g.mesh.reset();return std::unexpected(bound.error());}
        }
        unsigned count{};
        for(unsigned i=0;i<Tiles;++i) if(g.dirty[i]) {
            if(g.rebuild[i]) {
                auto result=g.mesh->replace_tile(tiles_[i],origin_,width_,scale_);
                if(!result) {g.mesh.reset();return std::unexpected(result.error());}
            }
            mask(*g.mesh,tiles_[i])??;
            ++count;
        }
        requested_.platforms=platforms;
        g.revision=requested_;g.dirty.reset();g.rebuild.reset();ready_=true;
        return count;
    }
    bool publish() noexcept {
        if(!ready_) return false;
        active_.store(1-active());ready_=false; // seq_cst: pairs with acquire()'s reader check
        return true;
    }
    class worker {
        friend class nav_world;
        generation* owner_;
        unsigned slot_;
        worker(generation& g,unsigned slot):owner_(&g),slot_(slot) {} // acquire() counted the reader
    public:
        worker(worker&& other) noexcept:owner_(std::exchange(other.owner_,nullptr)),slot_(other.slot_) {}
        ~worker(){
            if(!owner_) return;
            owner_->busy[slot_].store(false,std::memory_order_release);
            --owner_->readers;
        }
        auto revision() const noexcept {return owner_->revision;}
        auto find(point a,point b,unsigned short bit) noexcept {return owner_->queries[slot_]->find(a,b,bit);}
    };
    // Workers borrow reserved queries. Exhaustion must never trigger allocation.
    ibuki::result<worker> acquire() noexcept {
        for(;;) {
            const unsigned a=active_.load();
            auto& g=copies_[a];
            g.readers.fetch_add(1);
            if(active_.load()!=a) {g.readers.fetch_sub(1);continue;}
            if(!g.mesh) {g.readers.fetch_sub(1);return std::unexpected(ibuki::error::invalid_argument);}
            for(unsigned k=0;k<Workers;++k)
                if(!g.busy[k].exchange(true,std::memory_order_acquire)) return worker(g,k);
            g.readers.fetch_sub(1);
            return std::unexpected(ibuki::error::capacity_exhausted);
        }
    }
};
}
