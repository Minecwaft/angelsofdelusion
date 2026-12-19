export module miyako_tests.runtime_grid;
import std;
import ibuki;
import madi;
import reisa;
import miyako.ecs;
import madi.bench;

export namespace miyako_tests::runtime {
using neighbor3 = ibuki::neighbor3<reisa::entity>;
using bounds3 = ibuki::bounds3<reisa::entity>;
using overlap_pair = ibuki::overlap_pair<reisa::entity>;
using capsule3 = ibuki::capsule3<reisa::entity>;
[[=madi::Suite{"runtime","floor seams, clearance, publication and scratch budgets"}]]
void floors() {
    madi::EXPECT!(!ibuki::runtime_grid::open(~0u,2,2,~0u));
    auto grid=std::move(*ibuki::runtime_grid::open(8,8,2,128));
    std::array<ibuki::runtime_grid::visit,128> scratch{};
    std::array<unsigned,128> path{};
    auto find=[&](unsigned goal,unsigned radius=1){return grid.find(0,goal,radius,scratch,path);};
    ibuki::GridPathfinder<8,8> fixed;
    std::array<ibuki::GridCoord,64> baseline{};
    for(int i=0;i<64;++i) {
        auto n=fixed.find_path({0,0},{i%8,i/8},baseline);
        madi::REQUIRE!(n && *n==find(i)->length);
    }
    madi::EXPECT!(find(1)->visited<=4 && find(0)->visited==1);
    madi::EXPECT!(find(127)->length==0);
    madi::REQUIRE!(grid.connect(63,64).has_value());
    madi::EXPECT!(find(127)->length==30 && path[14]==63 && path[15]==64);
    std::array<ibuki::runtime_grid::edit,128> edits{};
    for(unsigned i=0;i<128;++i) edits[i]={i,2};
    edits[63].clearance=1;
    auto rev=grid.revision();
    madi::EXPECT!(!grid.publish(edits,rev,6,5) && grid.revision()==rev);
    madi::REQUIRE!(grid.publish(edits,rev,5,5).has_value());
    madi::EXPECT!(!grid.publish(edits,rev,5,5) && !find(127,2)->length);
    madi::EXPECT!(!grid.find(0,127,1,{},path) && !grid.find(0,127,1,scratch,{}));
    auto counts=madi::bench::count([&]{for(unsigned i=0;i<128;++i) madi::bench::do_not_optimize!(find(i));});
    madi::EXPECT!(counts && counts->allocations_tracked && counts->allocations==0);
}
[[=madi::Suite{"runtime","crowded separation is stable under reorder and rejects stale neighbors"}]]
void crowded() {
    std::array<neighbor3,64> crowd{};
    for(unsigned i=0;i<crowd.size();++i) crowd[i].id=reisa::entity::make(i,1);
    auto first=crowd.front(),last=crowd.back();
    auto left=ibuki::separation<reisa::entity>(first,crowd);
    madi::REQUIRE!(left && (*left)[0]==-63*256 && (*ibuki::separation<reisa::entity>(last,crowd))[0]==63*256);
    std::array<neighbor3,2> line{neighbor3{crowd[1].id,{1,0,0}},neighbor3{crowd[2].id,{-15,0,0}}};
    auto weighted=ibuki::separation<reisa::entity>(first,line);
    madi::REQUIRE!(weighted && (*weighted)[0]==-112);
    line[0].position[0]=std::numeric_limits<int>::min();
    line[1].position[0]=std::numeric_limits<int>::max();
    madi::EXPECT!((*ibuki::separation<reisa::entity>(first,line))[0]==0);
    std::ranges::reverse(crowd);
    madi::EXPECT!(left==ibuki::separation<reisa::entity>(first,crowd));
    crowd[0].id=reisa::entity::make(0,2);
    madi::EXPECT!(!ibuki::separation<reisa::entity>(first,crowd));
}
[[=madi::Suite{"runtime","3D sweep matches brute force and historical poses reject stale generations"}]]
void neighborhoods() {
    std::array<bounds3,32> boxes{};
    std::array<overlap_pair,496> expected{},actual{};
    for(unsigned t=0;t<100;++t) {
        unsigned n=0;
        for(unsigned i=0;i<32;++i) {
            auto& b=boxes[i];
            b.id=reisa::entity::make(i,1);
            for(unsigned axis=0;axis<3;++axis) {
                b.low[axis]=int((i*17+t*13+i*t*axis)%37);
                b.high[axis]=b.low[axis]+int(t%17);
            }
            if(!i) { b.low[0]=std::numeric_limits<int>::min(); b.high[0]=std::numeric_limits<int>::max(); }
            for(unsigned j=0;j<i;++j) if(b.overlaps(boxes[j])) expected[n++]={boxes[j].id,b.id};
        }
        std::sort(expected.begin(),expected.begin()+n);
        madi::REQUIRE!(*ibuki::overlaps3<reisa::entity>(boxes,actual)==n && std::equal(expected.begin(),expected.begin()+n,actual.begin()));
        if(n) madi::EXPECT!(!ibuki::overlaps3<reisa::entity>(boxes,std::span(actual).first(n-1)));
    }
    ibuki::hitbox_history<3,32,2,bounds3> bones;
    std::array<bounds3,2> limbs{{{reisa::entity::make(1,1),{},{1,1,1}},{reisa::entity::make(1,1),{},{2,2,2}}}};
    madi::REQUIRE!(bones.record(2,limbs).has_value());
    madi::EXPECT!(bones.lookup(2,limbs[0].id,1)->high[0]==2 && !bones.lookup(2,limbs[0].id,2));
    limbs[1].id=reisa::entity::make(1,2);
    madi::EXPECT!(!bones.record(3,limbs) && bones.lookup(2,limbs[0].id,1).has_value());
    ibuki::hitbox_history<3,32,2,capsule3> capsules;
    std::array shapes{capsule3{limbs[0].id,{1,2,3},{4,5,6},2}};
    madi::REQUIRE!(capsules.record(1,shapes).has_value());
    madi::EXPECT!(capsules.lookup(1,limbs[0].id)->radius==2);
    ibuki::hitbox_history<3,32,1,bounds3> history;
    madi::REQUIRE!(history.record(10,boxes).has_value());
    auto old=boxes[0];
    boxes[0].id=reisa::entity::make(old.id.index(),2);
    madi::REQUIRE!(history.record(11,boxes).has_value());
    madi::EXPECT!(history.lookup(10,old.id)->low==old.low && !history.lookup(10,boxes[0].id));
    boxes[1].id=old.id;
    madi::EXPECT!(!ibuki::overlaps3<reisa::entity>(boxes,actual) && !history.record(12,boxes));
    madi::EXPECT!(history.record(13,{}) && !history.lookup(10,old.id));
}
}
