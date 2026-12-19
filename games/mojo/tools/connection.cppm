export module mojo.connection_check;
import std;
import doro;
import hoshino;
import sunna;
import mojo.online;
import mojo.coop;

export namespace mojo_checks {
// Co-op deviation: only the explicitly selected rendezvous check contacts a public service.
enum class route { loopback, fallback, rendezvous };
int check_connection(route mode) {
    const bool live_check = mode == route::rendezvous;
    const bool fallback = mode == route::fallback;
    using namespace mojo::online;
    using namespace std::chrono;
    if(!doro::start()) return 1;
    defer { (void)doro::stop(); };
    auto b=std::make_unique<mojo::sim::board>();
    b->stages[0].layout.initial.z=10000;
    auto begin=steady_clock::now();
    auto h=std::make_unique<session>(*b,std::nullopt,!live_check);
    // Hold a silent loopback endpoint so the IPv4 join deterministically times out.
    std::optional<sunna::rio_endpoint> silent;
    rendezvous_config cfg{};
    cfg.check_echo=live_check;
    if(fallback) {
        auto local=sunna::rio_endpoint::open({.bind=sunna::address::loopback_v4(0)});
        if(!local) return 1;
        silent.emplace(std::move(*local));
        cfg.server={.name{L"127.0.0.1"},.port=silent->local_address().port};
    }
    std::unique_ptr<session> g;
    auto deadline=steady_clock::now()+seconds(12);
    frame a{},c{};
    hoshino::clock::service_timer poll_timer;
    bool started=false,left=false,moved=false,returning=false;
    // Co-op deviation: measure prediction on both ends of a real loopback
    // collision, including same-tick corrections and worker delivery delay.
    struct probe {
        unsigned hit{},predicted{},depth{},corrections{},last{};
        unsigned long long worst_us{};
        unsigned worst_tick{},overdue{};
        void sample(const frame &f) {
            depth=std::max(depth,f.count);
            auto current=f.tick+f.count;
            bool correction=current==last;
            corrections+=correction;
            last=current;
            auto now=sunna::now();
            if(!correction && now>f.clock.last) {
                overdue+=now>=f.clock.next;
                if((now-f.clock.last).count()>worst_us) {
                    worst_us=(now-f.clock.last).count();
                    worst_tick=f.at(f.count).world.tick;
                }
            }
            for(unsigned i=0;i<=f.count;++i) {
                auto &s=f.at(i);
                unsigned t=s.world.tick;
                if(s.history[t%8][0].pair_hits && i && !predicted) predicted=t;
                if(!i && !hit) for(unsigned k=t>7?t-7:1;k<=t;++k)
                    if(s.history[k%8][0].pair_hits) {hit=k;break;}
            }
        }
    } host_stats,guest_stats;
    std::unique_ptr<session> late;
    while(steady_clock::now()<deadline) {
        if(h->state==status::failed || (g && g->state==status::failed)) {
            std::println("Failed: {}",h->state==status::failed?h->error():g->error());
            return 1;
        }
        if(h->state==status::waiting && !g && !left) {
            auto code=h->offer().encode();
            auto v=invite::decode({code.data(),code.size()});
            if(!v) return 2;
            if(live_check) {
                if(!sunna::nat::unicast(v->target())) {std::println("Registration failed");return 2;}
                v->address={}; // Do not allow IPv6 to mask a failed punch.
            }
            if(fallback) v->ipv4={192,0,2,1};
            g=std::make_unique<session>(*b,v,false,cfg);
        }
        if(!started && h->state==status::connected && g && g->state==status::connected) {
            if(live_check) {
                if(!g->ipv4_connected) return 2;
                std::println("IPv4 encrypted admission {} ms",duration_cast<milliseconds>(steady_clock::now()-begin).count());
            }
            started=h->start(mojo::sim::start(*b));
        }
        while(h->poll(a)) host_stats.sample(a);
        if(g) while(g->poll(c)) guest_stats.sample(c);
        if(g && !moved && c.confirmed.world.tick>2) {
            moved=g->submit({.x=1});
        }
        if(g && !returning && c.confirmed.world.tick>32 && a.confirmed.world.tick>32) {
            if(!moved || a.confirmed.view(1).position==a.confirmed.view(0).position) return 5;
            if(c.slot!=1 || a.slot || c.confirmed.active!=3) return 3;
            returning=g->submit({.x=-1});
        }
        if(g && host_stats.hit && guest_stats.hit) {
            for(auto &p:{host_stats,guest_stats})
                std::println("Impact predicted {} confirmed {} peak lead {} corrections {} max new tick age {} us at {} overdue {}",
                             p.predicted,p.hit,p.depth,p.corrections,p.worst_us,p.worst_tick,p.overdue);
            if(host_stats.hit!=guest_stats.hit) return 7;
            if(live_check) {
                std::println("IPv4 rendezvous and two-way gameplay passed");
                return 0;
            }
            left=true;g.reset();
        }
        if(left && a.confirmed.active==1 && a.confirmed.world.tick>c.confirmed.world.tick) {
            if(!late) late=std::make_unique<session>(*b,h->offer());
            if(late->state==status::running || late->state==status::connected) return 6;
            if(late->state!=status::failed) {poll_timer.wait(milliseconds(1));continue;}
            std::println("IPv6 encrypted co-op passed at tick {}",a.confirmed.world.tick);
            return 0;
        }
        poll_timer.wait(milliseconds(1));
    }
    std::println("Timeout during co-op check {} {}",int(h->state.load()),g?int(g->state.load()):-1);
    return 4;
}
}
