export module miyako_tests.navmesh;
import std;
import ibuki;
import ibuki.nav;
import madi;
import madi.bench;
import reisa;
#ifdef MIYAKO_NETWORK_FIXTURE
import sunna;
import miyako.ecs;
#endif

export namespace miyako_tests::navigation {
#ifdef MIYAKO_NETWORK_FIXTURE
struct movement {
    using state=int;
    using input=int;
    static void advance(int& x,int step,std::uint64_t) noexcept {x=std::clamp(x+step,-32,32);}
};
[[=madi::Suite{"navigation","owner prediction and platform poses replay 10000 authoritative ticks"}]]
void arena() {
    auto run=[]()->std::uint64_t {
        ibuki::platforms<1> lifts;
        auto lift=lifts.insert({{},0,1});
        sunna::owner_prediction<movement,4> owner;
        auto key=sunna::stream_key{0,1};
        if(!lift || !owner.bind(key,0,0)) return 0;
        ibuki::hitbox_history<8,1,2,ibuki::capsule3<reisa::entity>> history;
        auto actor=reisa::entity::make(0,1);
        int authority=0;
        std::uint64_t hash=1;
        for(unsigned i=1;i<=10000;++i) {
            int height=int(i%20);
            if(!lifts.move(*lift,{{0,float(height),0},0,height?0u:1u})) return 0;
            auto local=i%64<32?1:-1;
            if(!owner.predict(local)) return 0;
            movement::advance(authority,i%9?local:0,i);
            auto point=lifts.get(*lift)->world({float(authority),1,0});
            int x=int(point[0]),y=int(point[1]);
            ibuki::capsule3<reisa::entity> poses[]{{actor,{x,y,0},{x,y+1,0},1},{actor,{x,y+1,0},{x,y+2,0},1}};
            if(!history.record(i,poses)) return 0;
            if(i>=4 && i%2==0) {
                auto old=history.lookup(i-2,actor,1);
                if(!old || owner.reconcile(key,i-2,old->a[0])!=2) return 0;
            }
            hash=hash*37+unsigned(owner.current())+unsigned(y);
        }
        if(owner.reconcile(key,10000,authority)!=0 || authority!=owner.current()) return 0;
        return hash;
    };
    auto first=run();
    std::uint64_t second{};
    auto audit=madi::bench::count([&]{second=run();});
    madi::EXPECT!(first && first==second && audit && audit->allocations_tracked && !audit->allocations);
}
#endif
[[=madi::Suite{"navigation","stacked Detour triangles and baked radius classes"}]]
void surfaces() {
    using surface=ibuki::nav_mesh;
    constexpr unsigned short vertices[]{0,0,0,0,0,8,8,0,8,8,0,0,0,4,0,0,4,8,8,4,8};
    constexpr surface::triangle faces[]{{0,1,2,3},{0,2,3,1},{4,5,6,3}};
    auto mesh=surface::open(vertices,faces);
    madi::REQUIRE!(mesh.has_value());
    auto query=mesh->worker();
    madi::REQUIRE!(query.has_value());
    auto path=query->find({1,0,6},{6,0,1},1);
    madi::REQUIRE!(path && path->count==2 && path->xyz[3]==6);
    madi::EXPECT!(!query->find({1,0,6},{6,0,1},2));
    madi::EXPECT!(!query->find({1,0,6},{1,4,6},1));
    madi::EXPECT!(query->find({1,4,6},{1,4,3},2).has_value());
    // Only the accepted waypoint packet enters simulation. Replay its bytes
    // at different presentation rates without another service call.
    auto packet=std::bit_cast<std::array<std::byte,sizeof(surface::waypoints)>>(*path);
    auto restored=std::bit_cast<surface::waypoints>(packet);
    auto follow=[](const surface::waypoints& points,unsigned frames) {
        unsigned index=0;
        float x=points.xyz[0];
        for(unsigned tick=0;tick<100;++tick) {
            for(unsigned i=0;i<frames;++i) madi::bench::do_not_optimize!(x);
            if(index+1<points.count) x=points.xyz[3*(++index)];
        }
        return x;
    };
    madi::EXPECT!(follow(*path,1)==follow(restored,4));
    std::array<surface::tile,2> tiles{{{0,0,std::span(vertices).first(12),std::span(faces).first(2)},
                                       {1,0,std::span(vertices).first(12),std::span(faces).first(2)}}};
    ibuki::nav_world<2,4> world;
    madi::REQUIRE!(world.open(tiles,{-4,-1,-2},8,0.5f).has_value());
    auto revision=world.revision();
    auto id=world.insert({{2,-1,0},{0.2f,1,0.2f},ibuki::footprint::cylinder,0,1,10});
    madi::REQUIRE!(id.has_value());
    {
        auto original=world.acquire();
        madi::REQUIRE!(original && world.stage()==1 && world.publish());
        auto blocked=world.acquire();
        madi::REQUIRE!(blocked && original->revision()==revision && blocked->revision()!=revision);
        madi::EXPECT!(original->find({-3.5f,-1,1},{3,-1,-1.5f},1).has_value());
        madi::EXPECT!(!blocked->find({-3.5f,-1,1},{3,-1,-1.5f},1));
        world.expire(10);
        madi::EXPECT!(!world.stage() && !world.publish());
    }
    madi::REQUIRE!(!world.remove(*id) && world.stage()==1 && world.publish());
    auto moving=world.insert({{-2,-1,0},{1,1,1},ibuki::footprint::box});
    madi::REQUIRE!(moving && world.stage() && world.publish());
    madi::REQUIRE!(world.move(*moving,{{2,-1,0},{1,1,1},ibuki::footprint::oriented,0.5f}).has_value());
    madi::REQUIRE!(world.stage()==2 && world.publish());
    madi::REQUIRE!(world.remove(*moving) && world.stage() && world.publish());
    auto restored_route=world.acquire();
    madi::REQUIRE!(restored_route && restored_route->find({-3.5f,-1,1},{3,-1,-1.5f},1));
    auto bad=tiles[1];bad.faces={};
    madi::REQUIRE!(world.replace(1,bad).has_value());
    madi::EXPECT!(!world.stage() && !world.publish());
    madi::REQUIRE!(world.replace(1,tiles[1]) && world.stage() && world.publish());
    ibuki::platforms<1> lifts;
    auto lift=lifts.insert({{},0,1});
    using enum ibuki::ride_step;
    madi::REQUIRE!(lift && lifts.next(*lift,1,2,false)==board);
    madi::REQUIRE!(lifts.move(*lift,{{0,5,0},0,0}).has_value());
    madi::EXPECT!(lifts.next(*lift,1,2,true)==ride && lifts.get(*lift)->world({1,1,1})[1]==6);
    madi::REQUIRE!(lifts.move(*lift,{{0,10,0},0,2}).has_value());
    madi::EXPECT!(lifts.next(*lift,1,2,true)==disembark);
    madi::REQUIRE!(lifts.remove(*lift).has_value());
    madi::EXPECT!(lifts.next(*lift,1,2,true)==replan);
    auto shared=surface::open(tiles,{-4,-1,-2},8,0.5f);
    madi::REQUIRE!(shared.has_value());
    auto left=shared->worker(),right=shared->worker();
    madi::REQUIRE!(left && right);
    auto cross=left->find({-3.5f,-1,1},{3,-1,-1.5f},1);
    madi::EXPECT!(cross && !cross->partial && cross->count==2);
    madi::REQUIRE!(shared->set_classes(1,0,1,0).has_value());
    madi::EXPECT!(!right->find({-3.5f,-1,1},{3,-1,-1.5f},1));
    constexpr surface::triangle invalid[]{{2,1,0,1}};
    madi::EXPECT!(!surface::open(vertices,invalid));
}

[[=madi::Suite{"navigation","tile polygon budget and a reserved query pool"}]]
void budget() {
    using surface=ibuki::nav_mesh;
    constexpr unsigned short vertices[]{0,0,0,0,0,8,8,0,8,8,0,0,0,4,0,0,4,8,8,4,8};
    constexpr surface::triangle faces[]{{0,1,2,3},{0,2,3,1},{4,5,6,3}};
    std::array<surface::tile,2> tiles{{{0,0,std::span(vertices).first(12),std::span(faces).first(2)},
                                       {1,0,std::span(vertices).first(12),std::span(faces).first(2)}}};
    const surface::tile dense{1,0,std::span(vertices),std::span(faces)}; // 3 polygons
    ibuki::nav_world<2,4,2> tight;
    madi::REQUIRE!(tight.open(tiles,{-4,-1,-2},8,0.5f).has_value());
    madi::EXPECT_MATCH!(tight.replace(1,dense), {.error: reisa::error::capacity_exhausted});
    madi::EXPECT!(!tight.open(tiles,{-4,-1,-2},8,0.5f,1)); // below the densest tile
    ibuki::nav_world<2,4,2> roomy;
    madi::REQUIRE!(roomy.open(tiles,{-4,-1,-2},8,0.5f,3).has_value());
    madi::REQUIRE!(roomy.replace(1,dense).has_value());
    madi::REQUIRE!(roomy.stage()==1u && roomy.publish());
    {
        auto a=roomy.acquire(),b=roomy.acquire();
        madi::REQUIRE!(a && b);
        madi::EXPECT_MATCH!(roomy.acquire(), {.error: reisa::error::capacity_exhausted});
        madi::EXPECT!(a->find({-3.5f,-1,1},{3,-1,-1.5f},1).has_value());
    }
    auto counted=madi::bench::count([&] {
        for(unsigned i=0;i<100;++i) {
            auto w=roomy.acquire();
            madi::bench::do_not_optimize!(w.has_value());
        }
    });
    madi::REQUIRE!(counted.has_value());
    madi::EXPECT!(counted->allocations_tracked && counted->allocations==0u);
}
}
