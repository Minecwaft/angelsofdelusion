export module sunna_fixture.arena;
import std;
import sunna;

export namespace arena {
struct [[=sunna::wire{}]] controls { int axis, action; };
struct frame {
    [[=sunna::replicated]] std::array<int,2> x{}, speed{}, score{}, cooldown{};
    constexpr bool operator==(const frame&) const = default;
};
template<bool Racing, bool Verify=false> struct game {
    static constexpr bool replay_elision_safe = true, verify_snapshots = Verify;
    using state = frame;
    static constexpr auto disclosure = ::sunna::input_disclosure::shared;
    using input = controls;
    static void step(frame& f, std::span<const controls> players, sunna::tick) noexcept {
        for (unsigned i=0;i<2;++i) {
            const auto p = players[i];
            if constexpr (Racing) {
                f.speed[i] = std::clamp(f.speed[i] + (p.action ? -4 : p.axis),0,32);
                f.x[i] += f.speed[i];
                if (f.x[i]>=4096) { f.x[i]-=4096; ++f.score[i]; }
            } else {
                f.x[i] = std::clamp(f.x[i]+p.axis,-8,8);
                if (f.cooldown[i]) --f.cooldown[i];
            }
        }
        if constexpr (Racing) {
            if (std::abs(f.x[0]-f.x[1])<3) {
                const int average=(f.speed[0]+f.speed[1])/2;
                f.speed.fill(average);
            }
        } else if (std::abs(f.x[0]-f.x[1])<=4) {
            // Both attacks resolve against the same pre-hit inputs, allowing trades.
            for (unsigned i=0;i<2;++i) if (!f.cooldown[i] && players[i].action==1) {
                f.cooldown[i]=7;
                if (players[1-i].action!=2) ++f.score[i];
            }
        }
    }
};

template<bool Racing, bool Verify=false> struct run {
    using G = game<Racing,Verify>;
    using host = sunna::host<sunna::bus_endpoint>;
    using client = sunna::client_session<G,host>;
    using server = sunna::server_session<G,host>;
    sunna::memory_bus bus;
    std::optional<host> authority;
    std::array<std::optional<host>,2> peers;
    std::optional<server> sim;
    std::array<std::optional<client>,2> players;
    run(sunna::reconciliation mode, int latency=20000)
        : bus(sunna::bus_config{.seed=72,.link={.loss_ppm=10000,.latency=sunna::usec{latency},.jitter=sunna::usec{latency/8}}}) {
        sunna::host_config h{.fingerprint=sunna::session_fingerprint<G>()};
        sunna::session_config cfg{.max_players=2,.history=64,.correction=mode};
        cfg.comparison_budget=sunna::budget_for<G>(cfg).comparison_bytes;
        authority.emplace(*host::open(*bus.attach(),h));
        sim.emplace(*server::open(*authority,cfg));
        h.accept_incoming=false;
        for (unsigned i=0;i<2;++i) {
            auto& p=peers[i].emplace(*host::open(*bus.attach(),h));
            auto id=p.connect(authority->endpoint().local_address(),bus.now());
            players[i].emplace(*client::open(p,*id,cfg));
        }
    }
    void advance() noexcept {
        auto ignore=[](const auto&) noexcept {};
        sim->update(bus.now(),ignore);
        for (auto& p:players) {
            int t=int(p->current_tick()%600)+p->slot()*3;
            if constexpr (Racing) p->submit({1,t%89<5});
            else p->submit({t%32<16 ? -1 : 1,t%19<3 ? 2 : int(t%9<4)});
            p->update(bus.now(),ignore);
        }
        bus.advance(sunna::usec{16667});
    }
};
}
