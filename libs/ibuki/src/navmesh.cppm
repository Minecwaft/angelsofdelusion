module;
#include <recastnavigation/DetourNavMeshBuilder.h>
#include <recastnavigation/DetourNavMeshQuery.h>
#include <recastnavigation/DetourAlloc.h>
export module ibuki.nav:mesh;
import hoshino;
import std;
import ibuki;

export namespace ibuki {
class nav_mesh {
    struct release {
        void operator()(dtNavMeshQuery* p) const noexcept { dtFreeNavMeshQuery(p); }
        void operator()(dtNavMesh* p) const noexcept { dtFreeNavMesh(p); }
    };
    std::unique_ptr<dtNavMesh,release> mesh_;
    unsigned max_polys_{};
    nav_mesh()=default;
public:
    using point=std::array<float,3>;
    struct [[=hoshino::packed{8, 2}]] triangle { unsigned short a,b,c,classes; };
    struct waypoints { unsigned count{},partial{}; float xyz[96]{}; };
    static_assert(sizeof(triangle)==8 && std::is_trivially_copyable_v<waypoints>);
    struct connection { point from,to; float radius; unsigned short classes; bool both; };
    struct tile {
        int x,z;
        std::span<const unsigned short> xyz;
        std::span<const triangle> faces;
        std::span<const connection> links{};
    };
    // Build replacement tiles on the loader. World position is origin + (tile offset + vertex) * cell.
    static ibuki::result<nav_mesh> open(std::span<const tile> tiles,point origin,
                                       unsigned width,float cell,unsigned max_polys=0) noexcept {
        using enum ibuki::error;
        if(tiles.empty() || tiles.size()>4096 || !width || width>65535 ||
           !std::isfinite(cell) || cell<=0 || !std::isfinite(width*cell)) return std::unexpected(invalid_argument);
        for(float v:origin) if(!std::isfinite(v)) return std::unexpected(invalid_argument);
        dtNavMeshParams config{};
        std::copy(origin.begin(),origin.end(),config.orig);
        config.tileWidth=config.tileHeight=width*cell;
        config.maxTiles=tiles.size();
        for(auto& t:tiles) {
            if(t.faces.empty() || t.faces.size()>16384 || t.links.size()>16384-t.faces.size())
                return std::unexpected(invalid_argument);
            config.maxPolys=std::max(config.maxPolys,int(t.faces.size()+t.links.size()));
        }
        if(max_polys) {
            if(max_polys<unsigned(config.maxPolys) || max_polys>16384) return std::unexpected(invalid_argument);
            config.maxPolys=int(max_polys);
        }
        nav_mesh out;
        out.max_polys_=unsigned(config.maxPolys);
        out.mesh_.reset(dtAllocNavMesh());
        if(!out.mesh_ || dtStatusFailed(out.mesh_->init(&config))) return std::unexpected(reserve_failed);
        for(auto& t:tiles) out.add(t,origin,width,cell)??;
        return out;
    }
    static ibuki::result<nav_mesh> open(std::span<const unsigned short> xyz,
                                        std::span<const triangle> faces,point origin={},float cell=1) noexcept {
        tile t{0,0,xyz,faces};
        return open(std::span(&t,1),origin,65535,cell);
    }
    unsigned max_polys() const noexcept { return max_polys_; }
    // Loader-only. The destination must be an unpublished generation.
    ibuki::result<void> replace_tile(tile part,point origin,unsigned width,float cell) noexcept {
        if(part.faces.size()+part.links.size()>max_polys_) return std::unexpected(ibuki::error::capacity_exhausted);
        auto ref=mesh_->getTileRefAt(part.x,part.z,0);
        if(!ref || dtStatusFailed(mesh_->removeTile(ref,nullptr,nullptr))) return std::unexpected(ibuki::error::invalid_argument);
        return add(part,origin,width,cell);
    }
    // Only at a publication barrier with every worker quiescent.
    ibuki::result<void> set_classes(int x,int z,unsigned face,unsigned short classes) noexcept {
        auto* t=mesh_->getTileAt(x,z,0);
        if(!t || face>=unsigned(t->header->polyCount)) return std::unexpected(ibuki::error::invalid_argument);
        auto ref=mesh_->getPolyRefBase(t)|face;
        if(dtStatusFailed(mesh_->setPolyFlags(ref,classes))) return std::unexpected(ibuki::error::invalid_argument);
        return {};
    }
private:
    ibuki::result<void> add(const tile& part,point origin,unsigned width,float cell) noexcept {
        using enum ibuki::error;
        auto xyz=part.xyz;
        auto faces=part.faces;
        if(xyz.size()%3 || xyz.size()<9 || xyz.size()/3>=65535 || faces.empty() || faces.size()>16384 || part.links.size()>16384-faces.size())
            return std::unexpected(invalid_argument);
        dtNavMeshCreateParams p{};
        p.verts=xyz.data();
        p.vertCount=xyz.size()/3;
        p.polyCount=faces.size();
        p.nvp=3;
        p.cs=p.ch=cell;
        p.tileX=part.x;
        p.tileY=part.z;
        origin[0]+=float(part.x)*(width*cell);
        origin[2]+=float(part.z)*(width*cell);
        for(unsigned d=0;d<3;++d) {
            p.bmin[d]=origin[d];
            p.bmax[d]=origin[d]+(d==1?65536:width)*cell;
            if(!std::isfinite(p.bmax[d]) || !(p.bmax[d]>p.bmin[d])) return std::unexpected(invalid_argument);
        }
        p.walkableHeight=2;
        p.walkableClimb=1;
        for(unsigned i=0;i<xyz.size();++i) if(i%3!=1 && xyz[i]>width) return std::unexpected(invalid_argument);
        auto polys=hoshino::memory::fixed_array<unsigned short>::open(6*faces.size()) ?? [](auto) { return ibuki::error::commit_failed; };
        auto flags=hoshino::memory::fixed_array<unsigned short>::open(faces.size()) ?? [](auto) { return ibuki::error::commit_failed; };
        auto areas=hoshino::memory::fixed_array<unsigned char>::open(faces.size()) ?? [](auto) { return ibuki::error::commit_failed; };
        struct edge { unsigned short a,b; unsigned slot; };
        auto edges=hoshino::memory::fixed_array<edge>::open(faces.size()*3) ?? [](auto) { return ibuki::error::commit_failed; };
        for(unsigned i=0;i<faces.size();++i) {
            auto [a,b,c,classes]=faces[i];
            if(std::max({a,b,c})>=p.vertCount || !classes) return std::unexpected(invalid_argument);
            auto dx=[&](unsigned v){return std::int64_t(xyz[3*v])-xyz[3*a];};
            auto dz=[&](unsigned v){return std::int64_t(xyz[3*v+2])-xyz[3*a+2];};
            if(dx(b)*dz(c)>=dz(b)*dx(c)) return std::unexpected(invalid_argument);
            flags[i]=classes;
            auto offset=6*i;
            polys[offset]=a;
            polys[offset+1]=b;
            polys[offset+2]=c;
            for(unsigned j=0;j<3;++j) {
                auto x=polys[offset+j],y=polys[offset+(j+1)%3];
                edges[3*i+j]={std::min(x,y),std::max(x,y),offset+j};
                polys[offset+3+j]=0xffff;
            }
        }
        auto key=[](edge e){return std::pair{e.a,e.b};};
        std::sort(edges.get(),edges.get()+faces.size()*3,[&](edge a,edge b){return key(a)<key(b);});
        for(unsigned i=1;i<faces.size()*3;++i) if(key(edges[i-1])==key(edges[i])) {
            auto x=edges[i-1].slot,y=edges[i].slot;
            if(polys[x]==polys[y] || polys[x+3]!=0xffff) return std::unexpected(invalid_argument);
            polys[x+3]=y/6;
            polys[y+3]=x/6;
        }
        for(unsigned i=0;i<faces.size()*3;++i) {
            auto [a,b,j]=edges[i];
            if(polys[j+3]!=0xffff) continue;
            auto border=[&](unsigned d,unsigned n){return xyz[3*a+d]==n && xyz[3*b+d]==n;};
            if(border(0,0)) polys[j+3]=0x8000;
            else if(border(2,width)) polys[j+3]=0x8001;
            else if(border(0,width)) polys[j+3]=0x8002;
            else if(border(2,0)) polys[j+3]=0x8003;
        }
        auto n=unsigned(part.links.size());
        auto verts=hoshino::memory::fixed_array<float>::open(6*n) ?? [](auto) { return ibuki::error::commit_failed; };
        auto radii=hoshino::memory::fixed_array<float>::open(n) ?? [](auto) { return ibuki::error::commit_failed; };
        auto masks=hoshino::memory::fixed_array<unsigned short>::open(n) ?? [](auto) { return ibuki::error::commit_failed; };
        auto directions=hoshino::memory::fixed_array<unsigned char>::open(n) ?? [](auto) { return ibuki::error::commit_failed; };
        auto zones=hoshino::memory::fixed_array<unsigned char>::open(n) ?? [](auto) { return ibuki::error::commit_failed; };
        for(unsigned i=0;i<n;++i) {
            const auto& link=part.links[i];
            if(!link.classes || !std::isfinite(link.radius) || link.radius<=0) return std::unexpected(invalid_argument);
            for(unsigned d=0;d<3;++d) {
                if(!std::isfinite(link.from[d]) || !std::isfinite(link.to[d])) return std::unexpected(invalid_argument);
                verts[6*i+d]=link.from[d];
                verts[6*i+3+d]=link.to[d];
            }
            radii[i]=link.radius;
            masks[i]=link.classes;
            directions[i]=link.both ? DT_OFFMESH_CON_BIDIR : 0;
            zones[i]=0;
        }
        p.offMeshConCount=n;
        p.offMeshConVerts=verts.get();
        p.offMeshConRad=radii.get();
        p.offMeshConFlags=masks.get();
        p.offMeshConDir=directions.get();
        p.offMeshConAreas=zones.get();
        p.polys=polys.get();
        p.polyFlags=flags.get();
        p.polyAreas=areas.get();
        unsigned char* data{};
        int bytes{};
        if(!dtCreateNavMeshData(&p,&data,&bytes)) return std::unexpected(reserve_failed);
        if(dtStatusFailed(mesh_->addTile(data,bytes,DT_TILE_FREE_DATA,0,nullptr))) {
            dtFree(data);
            return std::unexpected(invalid_argument);
        }
        return {};
    }
public:
    class nav_query {
        friend class nav_mesh;
        std::unique_ptr<dtNavMeshQuery,release> query_;
        nav_query()=default;
    public:
        // Points this query at another mesh (a rebuilt generation). Detour keeps its node pool
        // when the size is unchanged, so this allocates nothing.
        ibuki::result<void> bind(const nav_mesh& mesh) noexcept {
            if(dtStatusFailed(query_->init(mesh.mesh_.get(),2048))) return std::unexpected(ibuki::error::reserve_failed);
            return {};
        }
        // Query scratch belongs to this worker. The result is a bounded cold
        // payload. Keep only a route ID and cursor on each active agent.
        ibuki::result<waypoints> find(point from,point to,unsigned short radius_bit) noexcept {
            using enum ibuki::error;
            if(!std::has_single_bit(radius_bit)) return std::unexpected(invalid_argument);
            dtQueryFilter filter;
            filter.setIncludeFlags(radius_bit);
            auto locate=[&](point& pt) noexcept -> ibuki::result<dtPolyRef> {
                for(float x:pt) if(!std::isfinite(x)) return std::unexpected(invalid_argument);
                constexpr point extent{0.25f,0.5f,0.25f};
                dtPolyRef ref{};
                point nearest{};
                auto status=query_->findNearestPoly(pt.data(),extent.data(),&filter,&ref,nearest.data());
                if(dtStatusFailed(status) || !ref) return std::unexpected(invalid_argument);
                for(unsigned i=0;i<3;++i) if(std::abs(pt[i]-nearest[i])>extent[i]) return std::unexpected(invalid_argument);
                pt=nearest;
                return ref;
            };
            auto a=locate(from)??;
            auto b=locate(to)??;
            dtPolyRef corridor[256]{};
            int length{};
            auto status=query_->findPath(a,b,from.data(),to.data(),&filter,corridor,&length,256);
            if(dtStatusFailed(status) || !length) return std::unexpected(invalid_relation);
            waypoints result{};
            if(corridor[length-1]!=b) {
                if(!(status&(DT_BUFFER_TOO_SMALL|DT_OUT_OF_NODES))) return std::unexpected(invalid_relation);
                point end{};
                if(dtStatusFailed(query_->closestPointOnPoly(corridor[length-1],to.data(),end.data(),nullptr)))
                    return std::unexpected(invalid_relation);
                result.partial=1;
                to=end;
            }
            int count{};
            status=query_->findStraightPath(from.data(),to.data(),corridor,length,result.xyz,nullptr,nullptr,&count,32);
            if(dtStatusFailed(status)) return std::unexpected(capacity_exhausted);
            if(status&DT_BUFFER_TOO_SMALL) result.partial=1;
            result.count=count;
            return result;
        }
    };
    // The mesh must outlive its workers. Never share a query between workers.
    ibuki::result<nav_query> worker() const & noexcept {
        nav_query out;
        out.query_.reset(dtAllocNavMeshQuery());
        if(!out.query_ || dtStatusFailed(out.query_->init(mesh_.get(),2048)))
            return std::unexpected(ibuki::error::reserve_failed);
        return out;
    }
    ibuki::result<nav_query> worker() const && = delete;
};
using nav_query=nav_mesh::nav_query;
}
