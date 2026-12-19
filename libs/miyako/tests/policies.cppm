export module miyako_tests.policies;
import std;
import ibuki;
import miyako.ecs;
import madi;
import madi.bench;

export namespace miyako_tests::policies {
[[=madi::Suite{"grids","packed cells, signed coordinates and stacked floors"}]] void spatial(){
    using Space=ibuki::PackedGrid<reisa::entity,3,4,4,4,4>;
    Space grid;
    std::array<Space::item,3> rows{{
        {reisa::entity::make(1,1),{-4,0,-1}},
        {reisa::entity::make(2,1),{-4,0,3}},
        {reisa::entity::make(3,1),{-3,0,-1}}}};
    madi::REQUIRE!(grid.rebuild(rows,{-4,-4,-4},2).has_value());
    unsigned count=0;
    grid.radius({-4,0,-1},1,[&](auto e) noexcept {count|=1u<<e.index();});
    madi::EXPECT!(count==10);
    rows[0].position[0]=-5;
    madi::EXPECT!(!grid.rebuild(rows,{-4,-4,-4},2));
    madi::REQUIRE!(grid.rebuild(rows,{-4,-4,-4},2,Space::outside::skip).has_value());
    unsigned seen=0;
    grid.radius({-4,0,-1},2,[&](auto) noexcept {++seen;});
    madi::EXPECT!(grid.skipped()==1 && seen==1);
    using Hash=ibuki::SpatialHashGrid3D<reisa::entity, 4,1>;
    Hash hash;
    std::array<Hash::item,3> wide{};
    for(unsigned i=0;i<3;++i) wide[i]={rows[i].id,rows[i].position};
    wide[1].position[1]=std::numeric_limits<int>::max();
    madi::REQUIRE!(hash.rebuild(wide,2).has_value());
    seen=0;
    hash.radius({-4,0,-1},1,[&](auto) noexcept {++seen;});
    madi::EXPECT!(seen==2);
    hash.radius({0,0,0},~0u,[&](auto) noexcept {++seen;});
    madi::EXPECT!(seen==5);
    using Plane=ibuki::PackedGrid<reisa::entity,2,4,4,4>;
    Plane plane;
    std::array<Plane::item,1> single{{{reisa::entity::make(1,1),{0,0}}}};
    madi::REQUIRE!(plane.rebuild(single,{-2,-2},1).has_value());
    plane.radius({-1,0},1,[&](auto) noexcept {++count;});
    madi::EXPECT!(count==11);
}
[[=madi::Suite{"scripts","nested guarded phases, yields, replay and bounded reload"}]] void scripts() {
    using enum miyako::script_op;
    miyako::script<12,16> program;
    miyako::instruction code[]{{guard,63,2},{call,0,4},{action,1},{stop},{action,2},{wait,2},{resume},{stop}};
    std::array<bool,64> conditions{};
    miyako::script_cursor cursor{};
    madi::REQUIRE!(program.publish(code,1,64,3).has_value());
    auto step=[&]{return program.step(cursor,conditions);};
    madi::EXPECT!(**step()==1);
    conditions[63]=true;
    madi::REQUIRE!(program.publish(code,2,64,3).has_value());
    madi::REQUIRE!(**step()==2 && cursor.depth==1);
    auto saved=cursor;
    for(unsigned i=0;i<2;++i) {
        cursor=saved;
        madi::EXPECT!(!*step() && !*step() && **step()==1 && !cursor.depth);
    }
    code[0]={jump,0,14};
    madi::EXPECT!(!program.publish(code,3,64,3));
    code[0]={jump,0,0};
    madi::REQUIRE!(program.publish(code,3,64,3).has_value());
    madi::EXPECT!(!step() && cursor.revision==2);
}
using Grid=ibuki::FlowFieldGrid<23,17>;
[[=madi::Suite{"flow","bounded buckets agree with heap, walls, ties and fallback"}]] void buckets(){
    Grid g;
    Grid::Scratch x,y;
    Grid::Snapshot a,b;
    Grid::Buckets<4> work;
    bool same=true;
    for(unsigned t=0;t<128;++t){
        for(unsigned i=0;i<g.cell_count;++i)
            g.terrain[i]=(i*7+t)%11==0 ? Grid::blocked : 1+((i*i+t)%4);
        if(t%5==0) g.terrain[17]=500;
        g.terrain[0]=1;
        const auto topology=t%2?ibuki::FlowTopology::four_way_weighted:ibuki::FlowTopology::eight_way_weighted;
        same &= g.rebuild({0,0},topology,t,x,a).has_value() &&
                g.rebuild_bucketed({0,0},topology,t,y,b,work).has_value() &&
                x.distance==y.distance && a.directions==b.directions && a.generation==b.generation;
    }
    madi::EXPECT!(same);
}
[[=madi::Suite{"flow","staged terrain, bounded deadlines and rollback invalidation"}]] void workers(){
    using Fields=ibuki::ParallelFields<Grid,2>;
    static_assert(sizeof(Fields::request)<=64);
    Fields::request r{{3,4},ibuki::FlowTopology::eight_way_weighted,5,6};
    Grid grid{};
    Grid::Scratch scratch;
    Grid::Snapshot a,b;
    madi::REQUIRE!(grid.rebuild(r.goal,r.topology,5,scratch,a).has_value());
    for(unsigned n:{0,2}){
        auto owner=Fields::open(n,Grid::cell_count);
        madi::REQUIRE!(owner.has_value());
        auto& fields=**owner;
        madi::EXPECT!(!fields.submit(0,r));
        madi::REQUIRE!(fields.stage(0,grid) && fields.stage(1,grid));
        if(!n){
            madi::EXPECT!(!fields.submit(0,r) && fields.statistics().queue_full==1);
            continue;
        }
        madi::REQUIRE!(fields.submit(0,r).has_value());
        madi::EXPECT!(!fields.stage(0,grid) && !fields.submit(1,r));
        madi::EXPECT!(fields.publish(0,5,b)==false);
        // Only the test drains the worker. Simulation consumes recorded publication decisions.
        auto counts=madi::bench::count([&]{
            while(true){
                auto ready=fields.publish(0,6,b);
                if(ready || ready.error()!=ibuki::FlowError::not_ready) break;
                std::this_thread::yield();
            }
        });
        madi::EXPECT!(a.directions==b.directions && b.generation==5 && counts && counts->allocations==0);
        madi::EXPECT!(!fields.submit(1,r));
        fields.rewind();
        madi::REQUIRE!(fields.submit(1,r).has_value());
        auto overdue=fields.publish(1,7,b);
        madi::EXPECT!(!overdue && overdue.error()==ibuki::FlowError::expired && b.generation==5);
        fields.rewind();
        madi::REQUIRE!(fields.submit(0,r).has_value());
        fields.rewind();
        madi::EXPECT!(fields.publish(0,6,b)==false);
        std::array<float,1> v{42};
        madi::EXPECT!(!Grid::sample(a,1,1,v,{},v,v) && v[0]==42);
        madi::EXPECT!(Grid::sample(a,1,1,{},{},{},{}).has_value());
    }
}
}
