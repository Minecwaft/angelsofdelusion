export module miyako_tests.content;
import std;
import miyako;
import madi;

export namespace miyako_tests::content {
using namespace miyako::content;

[[=madi::Suite{"content","running trees, rollback-safe revision retention and rejection"}]]
void trees() {
    using enum kind;
    using enum outcome;
    using program=tree<8>;
    std::array<node,5> code{{
        {1,memory_sequence,1,2},{2,condition,0,0,63},{3,selector,3,2},
        {4,action,0,0,0},{5,action,0,0,1}}};
    std::array<std::byte,asset::bytes(5)> image{};
    madi::REQUIRE!(asset::encode<8>(42,1,64,2,code,image)==image.size());
    auto a=asset::decode<8>(42,image);
    image.back()^=std::byte{1};
    madi::EXPECT!(!asset::decode<8>(42,image));
    madi::REQUIRE!(a.has_value());
    std::array<bool,64> flags{};
    std::array responses{failure,running};
    std::array<execution<8>,1> actors{},scratch{};
    registry<8,2> versions;
    madi::REQUIRE!(versions.publish(*a,1,0,actors,scratch).has_value());
    auto& actor=actors[0];
    flags[63]=true;
    auto v=a->step(actor,flags,responses,1);
    madi::REQUIRE!(v && v->status==running && v->actions.size()==2 && v->actions[1]==1);
    flags[63]=false;
    auto snapshot=actor;
    auto b=program::compile(code,2,64,2);
    madi::REQUIRE!(b && versions.publish(*b,5,1,actors,scratch));
    responses[1]=success;
    auto old=versions.find(1);
    madi::REQUIRE!(old!=nullptr);
    auto replay=old->step(snapshot,flags,responses,6);
    auto resumed=b->step(actor,flags,responses,6);
    madi::EXPECT!(replay && resumed && replay->status==success && resumed->status==success);
    auto c=program::compile(code,3,64,2);
    madi::REQUIRE!(c && !versions.publish(*c,8,3,actors,scratch));
    madi::REQUIRE!(versions.publish(*c,8,5,actors,scratch).has_value());
    madi::EXPECT!(!versions.find(1) && versions.find(2));
    for(unsigned i=0;i<10000;++i) {
        flags[63]=i%3!=0;
        auto choice=c->step(actor,flags,responses,i);
        madi::REQUIRE!(choice && choice->status==(flags[63]?success:failure));
    }
    code[0].op=parallel;
    madi::EXPECT!(!program::compile(code,4,64,2));
    code[0].op=selector;code[0].first=0;
    madi::EXPECT!(!program::compile(code,4,64,2));
}

[[=madi::Suite{"content","nested state transitions, event priority and shallow history"}]]
void phases() {
    using H=hierarchy<4,4>;
    auto h=H::compile({{{1,none,1,0,none,none,true},{2,0,none,1,2,3},{3,0,none,4,5,6},{4,0,none,7}}},
        {{{1,3,1,9},{1,2,2,9},{0,3,9,9},{2,1,1,10,0,1}}},1,1,8);
    madi::REQUIRE!(h.has_value());
    H::instance live{};
    std::array flags{true};
    auto a=h->step(live,flags);
    madi::REQUIRE!(a && a->actions.size()==2 && a->actions[0]==0 && a->actions[1]==1);
    auto b=h->step(live,flags,9);
    madi::REQUIRE!(b && b->actions.size()==2 && b->actions[0]==3 && b->actions[1]==4);
    auto patch=H::compile({{{1,none,2,0,none,none,true},{3,0,none,4,5,6},{2,0,none,1,2,3},{4,0,none,7}}},
        {{{2,3,1,9},{2,1,2,9},{0,3,9,9},{1,2,1,10,0,1}}},2,1,8);
    madi::REQUIRE!(patch.has_value());
    auto migrated=patch->migrate(*h,live);
    madi::REQUIRE!(migrated && migrated->current.state==1 && migrated->history[0]==3);
    auto c=h->step(live,flags,10);
    madi::REQUIRE!(c && c->actions.size()==1 && c->actions[0]==5);
    auto d=h->step(live,flags,10);
    madi::EXPECT!(d && d->actions.size()==2 && d->actions[0]==6 && d->actions[1]==1);
}

[[=madi::Suite{"content","a composite resumes its last child only when it keeps history"}]]
void history() {
    auto reentered=[](bool keep) {
        using H=hierarchy<5,3>;
        auto h=H::compile({{{1,none,1},{2,0,2,none,none,none,keep},{3,1},{4,1},{5,0}}},
                          {{{2,3,1,1},{1,4,1,2},{4,1,1,3}}},1,0,0);
        if(!h) return none;
        H::instance live{};
        for(unsigned event:{none,1u,2u,3u})
            if(!h->step(live,{},event)) return none;
        return live.current.state;
    };
    madi::EXPECT!(reentered(false)==2u); // A's initial child
    madi::EXPECT!(reentered(true)==3u);  // the child A was in when it left
}

[[=madi::Suite{"content","dialogue suspension, replay and cancellation"}]]
void dialogue() {
    using enum miyako::script_op;
    miyako::script<8> p;
    miyako::instruction code[]{{wait_condition,0},{yield},{wait_event,7},{action,2},{stop}};
    madi::REQUIRE!(p.publish(code,1,1,3).has_value());
    miyako::script_cursor state{};
    std::array ready{false};
    madi::REQUIRE!(p.step(state,ready) && !state.pc);
    ready[0]=true;
    madi::REQUIRE!(p.step(state,ready) && state.pc==2);
    auto saved=state;
    madi::REQUIRE!(p.step(state,ready,4) && state.pc==2);
    auto v=p.step(state,ready,7);
    madi::EXPECT!(v && *v==2 && p.complete(state));
    p.cancel(saved);
    madi::EXPECT!(p.complete(saved));
}
}
