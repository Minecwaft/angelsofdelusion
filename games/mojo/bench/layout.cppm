export module mojo.layout_bench;
import std;
import madi.bench;
import mojo.step;
import mojo.stage;
import mojo.effects;
import mojo.assets;
import norma;

namespace mojo::layout_bench {
struct plan {
    std::vector<std::uint8_t> active;
    unsigned stars{};
    explicit plan(const stage::StageLayout &l) {
        using enum stage::render_style;
        for(unsigned i=0;i<l.elements.size();++i) {
            auto t=stage::traits_of(l.elements[i].kind);
            if(t.enemy || t.render==attractor || t.render==repulsor) active.push_back(std::uint8_t(i));
            stars+=t.render==infuser;
        }
    }
};
static_assert(sim::max_elements<=256);

template<bool Compiled> void actors(const stage::StageLayout &l,const plan &p,sim::World &w,sim::TickEvents &e) {
    auto apply=[&](unsigned i) {
        auto &elem=l.elements[i];
        if(elem.kind==21 || elem.kind==22)
            sim::field(w,w,elem.center,elem.kind==21?l.attraction:l.repulsion);
        if(stage::enemy_kind(elem.kind) && !w.broken.test(i)) {
            sim::enemy_contact(w,w,l,i,e);
            if(!w.broken.test(i)) sim::advance_enemy(w,l,i);
        }
    };
    if constexpr(Compiled) for(auto i:p.active) apply(i);
    else for(unsigned i=0;i<l.elements.size();++i) apply(i);
}

bool compare(std::string_view name,auto scan,auto indexed,auto reset) {
    auto counts=madi::bench::count([&]{ reset(); scan(); reset(); indexed(); });
    if(!counts || !counts->allocations_tracked || counts->allocations || counts->frees) return false;
    auto timing=madi::bench::measure_pair(scan,reset,indexed,reset,madi::bench::adaptive{
        .epochs=31,.min_time=std::chrono::milliseconds(1),.max_time=std::chrono::seconds(20),.resamples=4096});
    if(!timing || timing->subject.epochs!=31 || !(timing->ratio_ci_low>0)) return false;
    // One observation is one whole corpus pass. Epoch tails average many passes.
    std::array<std::array<double,301>,2> tails{};
    for(unsigned i=0;i<301;++i) for(unsigned turn:{0u,1u}) {
        auto j=turn^(i&1);
        using clock=std::chrono::steady_clock;
        reset();
        auto start=clock::now();
        if(j) indexed(); else scan();
        tails[j][i]=std::chrono::duration<double,std::nano>(clock::now()-start).count();
    }
    for(auto &row:tails) std::ranges::sort(row);
    std::println("{},{},{},{},{},{},{},{},{},{},{},{}",name,
        timing->baseline.ns_per_op,timing->subject.ns_per_op,timing->ratio,timing->ratio_ci_low,timing->ratio_ci_high,
        tails[0][285],tails[1][285],tails[0][297],tails[1][297],counts->thread_cycles,counts->context_switches);
    return true;
}
}

export namespace mojo::layout_bench {
// Startup hashes the same mounted revision in board::open and board::title.
// Isolate the two calls from decoding, rendering and device initialization.
int review_cost() {
    auto src=assets::DiscAssetSource::open_game("games/mojo/rom/Mojo! (USA).cue");
    if(!src) return 1;
    auto elf=src->reviewed();
    if(!elf) return 1;
    bool ok=true;
    auto once=[&]{ if(!src->reviewed()) ok=false; };
    auto twice=[&]{ once(); once(); };
    auto a=madi::bench::count(twice),b=madi::bench::count(once);
    if(!a || !b || !a->allocations_tracked || !b->allocations_tracked) return 1;
    auto pair=madi::bench::measure_pair(twice,once,madi::bench::adaptive{
        .epochs=31,.min_time=std::chrono::milliseconds(1),.max_time=std::chrono::seconds(60),.resamples=4096});
    if(!ok || !pair || pair->subject.epochs!=31 || !(pair->ratio_ci_low>0)) return 1;
    std::println("elf,archive,twice_ns,once_ns,ratio,low,high,twice_alloc,once_alloc,twice_cycles,once_cycles");
    std::println("{},{},{},{},{},{},{},{},{},{},{}",elf->length(),src->archive.input.length(),
        pair->baseline.ns_per_op,pair->subject.ns_per_op,pair->ratio,pair->ratio_ci_low,pair->ratio_ci_high,
        a->allocations,b->allocations,a->thread_cycles,b->thread_cycles);
    return 0;
}

int run() {
    auto src=assets::DiscAssetSource::open("games/mojo/rom/Mojo! (USA).cue");
    if(!src) return 1;
    auto board=sim::board::open(*src);
    if(!board) return 1;
    std::vector<plan> plans;
    std::vector<sim::World> seed;
    unsigned slots{},visits{},stars{},capacity{};
    for(unsigned i=0;i<board->stages.size();++i) {
        auto &l=board->stages[i].layout;
        if(l.elements.size()>sim::max_elements) return 1;
        auto &p=plans.emplace_back(l);
        slots+=l.elements.size();visits+=p.active.size();capacity+=p.active.capacity();
        unsigned count{};
        for(auto &el:l.elements) count+=sim::is_infuser_kind(el.kind);
        if(p.stars!=count) return 1;
        stars+=count;
        auto &initial=seed.emplace_back(sim::start(*board,i));
        for(unsigned trial=0;trial<3;++trial) {
            auto a=initial;
            if(trial==1) for(auto k:p.active) a.broken.set(k);
            if(trial==2) a.respawn=1;
            auto b=a;
            for(unsigned step=0;step<300;++step) {
                sim::TickEvents x{},y{};
                actors<false>(l,p,a,x);actors<true>(l,p,b,y);
                if(a!=b || x!=y) return 1;
            }
        }
    }
    std::println("# boards={} elements={} active={} stars={} plan_bytes={}",plans.size(),slots,visits,stars,
                 plans.size()*sizeof(plan)+capacity);
    std::println("pass,scan_ns,indexed_ns,ratio,low,high,scan_p95,indexed_p95,scan_p99,indexed_p99,cycles,switches");
    auto update=[&]<bool Cached>() {
        for(unsigned i=0;i<plans.size();++i) {
            auto w=seed[i];
            sim::TickEvents e{};
            actors<Cached>(board->stages[i].layout,plans[i],w,e);
            madi::bench::do_not_optimize!(w);
            madi::bench::do_not_optimize!(e);
        }
    };
    if(!compare("actors",[&]{update.template operator()<false>();},[&]{update.template operator()<true>();},[]{})) return 1;
    std::vector<effects::star_orbit> orbits(stars);
    auto advance=[&]<bool Cached>() {
        effects::random_sequence rng{};
        unsigned slot{};
        for(unsigned i=0;i<plans.size();++i) {
            if constexpr(Cached) for(unsigned k=0;k<plans[i].stars;++k) orbits[slot++].tick(rng);
            else for(auto &el:board->stages[i].layout.elements)
                if(sim::is_infuser_kind(el.kind)) orbits[slot++].tick(rng);
        }
        madi::bench::do_not_optimize!(rng.state);
        madi::bench::clobber!();
    };
    return compare("stars",[&]{advance.template operator()<false>();},[&]{advance.template operator()<true>();},
                   [&]{ std::ranges::fill(orbits,effects::star_orbit{}); })?0:1;
}
}
