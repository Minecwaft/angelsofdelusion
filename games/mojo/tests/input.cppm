export module mojo_tests.input;
import std;
import mojo.reference;
import nangong;
import mojo.readiness;
import madi;
import madi.bench;
import hoshino;

namespace mojo_tests::input {
using namespace nangong;
using packet = mojo::input_packet;
using trace = std::array<packet, 120>;
inline std::optional<hoshino::hash128> simulate(const trace &packets) {
    auto f = readiness::frame::open(32, readiness::scenario::arena);
    if (!f)
        return {};
    unsigned tick = 0;
    for (auto &pad : packets)
        if (!f->step(pad, ++tick))
            return {};
    return reisa::world_hash(f->w);
}
inline bool playback(unsigned hz, trace &out) {
    constexpr unsigned frequency = 10000003;
    timeline<32> q(frequency, mojo::tick_rate);
    constexpr std::array changes{event{0, 0, 1, 1},
                                 event{1, 0, 1, 0},
                                 event{200000, 1, 1, 4, {32767, -32768}},
                                 event{300000, 0, 1, 4, {-32768, 0}},
                                 event{350000, 0, 1, 0},
                                 event{frequency, 1, 1, 0, {}, change::unplug},
                                 event{frequency, 1, 1, 4},
                                 event{frequency + 1, 1, 2, 8},
                                 event{frequency + 2, 0, 0, 0, {}, change::blur},
                                 event{frequency + 3, 1, 2, 1},
                                 event{frequency + 4, 0, 0, 0, {}, change::focus},
                                 event{frequency + 4, 1, 2, 2}};
    std::uint64_t now = 0;
    unsigned input = 0, tick = 0;
    for (std::uint64_t frame = 1; tick < out.size(); ++frame) {
        now = hz ? frame * frequency / hz : now + (frame % 3 ? 43001 : 1100000);
        while (input < changes.size() && changes[input].time <= now)
            if (!q.push(changes[input++]))
                return false;
        while (tick < out.size()) {
            auto value = q.next<packet>(now);
            if (!value) {
                if (value.error() != error::early)
                    return false;
                break;
            }
            out[tick++] = *value;
        }
    }
    return true;
}
// The two actors are deliberately independent. A remote correction must
// replay the local actor's exact edges even when its neighbour was mispredicted.
struct actors {
    [[=sunna::replicated]] std::array<unsigned, 2> position{};
};
struct session_game : mojo::input_policy {
    using state = actors;
    static constexpr auto disclosure = ::sunna::input_disclosure::shared;
    static void step(state &s, std::span<const packet> pads, sunna::tick) noexcept {
        for (unsigned i = 0; i < 2; ++i) {
            const auto &p = pads[i];
            s.position[i] += p.held + 3 * p.pressed + 7 * p.released + p.axes[0] - 128u;
        }
    }
};
inline bool network(const trace &packets) {
    using host = sunna::host<sunna::bus_endpoint>;
    using layout = sunna::replicated_layout<actors>;
    constexpr sunna::host_config config{.fingerprint = sunna::session_fingerprint<session_game>()};
    constexpr sunna::session_config settings{.max_players = 2, .input_lead = 5, .prediction_diagnostics = true};
    sunna::memory_bus bus({.seed = 42, .link = {.latency = sunna::usec{2000}}});
    auto a = bus.attach(), b = bus.attach();
    if (!a || !b)
        return false;
    auto authority = host::open(*a, config), peer = host::open(*b, config);
    if (!authority || !peer)
        return false;
    auto server = sunna::server_session<session_game, host>::open(*authority, settings);
    auto id = peer->connect(authority->endpoint().local_address(), bus.now());
    if (!server || !id)
        return false;
    auto local = server->attach_local_player();
    auto client = sunna::client_session<session_game, host>::open(*peer, *id, settings);
    if (!local || !client)
        return false;
    auto packet_at = [&](sunna::tick t) noexcept {
        return t > 60 && t <= 60 + packets.size() ? packets[t - 61] : packet{};
    };
    auto ignore = [](const auto &) noexcept {};
    actors replay{};
    unsigned reads = 0, checked = 0;
    bool caught_up = false;
    for (unsigned ms = 0; ms < 3500; ++ms) {
        const auto t = server->current_tick() + 1;
        local->submit(packet{.held = t & 1u});
        if (server->update(bus.now(), ignore)) {
            auto inputs = server->inputs_at(t);
            auto hash = server->hash_at(t);
            if (!inputs || !hash || (*inputs)[1] != packet_at(t))
                return false;
            session_game::step(replay, *inputs, t);
            std::array<std::byte, layout::bytes> bytes{};
            layout::save(replay, bytes);
            if (*hash != hoshino::state_hash128(bytes))
                return false;
            ++checked;
        }
        if (ms % 33 == 0) {
            auto ran = client->update_with_inputs(bus.now(), ignore, [&](sunna::tick tick) noexcept {
                ++reads;
                return packet_at(tick);
            });
            caught_up |= ran > 1;
            if (client->ready()) {
                auto confirmed = client->server_tick();
                auto expected = server->hash_at(confirmed);
                if (!expected || client->predicted_hash(confirmed) != *expected)
                    return false;
                auto predicted = replay;
                for (auto i = server->current_tick() + 1; i <= client->current_tick(); ++i)
                    session_game::step(predicted, std::array{packet{}, packet_at(i)}, i);
                if (client->current().position[1] != predicted.position[1])
                    return false;
            }
        }
        bus.advance(sunna::usec{1000});
    }
    const auto &stats = client->stats();
    return checked > 200 && caught_up && reads == stats.ticks && stats.resimulated_ticks &&
           stats.mispredictions && !stats.desyncs && client->status() && server->status();
}
}
export namespace mojo_tests::input {
[[=madi::Suite{"input", "Sunna catch-up and replay preserve per-tick packets"}]] void prediction() {
    trace packets{};
    madi::REQUIRE!(playback(30, packets));
    madi::EXPECT!(network(packets));
}
[[=madi::Suite{"input", "presentation independent packets and edges"}]] void schedules() {
    trace ref{};
    madi::REQUIRE!(playback(60,ref));
    madi::EXPECT!(ref[0].pressed==1 && ref[0].released==1 && ref[0].held==0);
    madi::EXPECT!(ref[1].axes[0]==0 && ref[1].axes[1]==128 && ref[1].held==4);
    madi::EXPECT!(ref[2].axes[0]==255 && ref[2].axes[1]==0 && ref[2].released==0);
    madi::EXPECT!(ref[59].released==4 && ref[59].held==0 && ref[59].axes[0]==128);
    madi::EXPECT!(ref[60].pressed==10 && ref[60].released==8 && ref[60].held==2);
    auto expected = simulate(ref);
    madi::REQUIRE!(expected.has_value());
    for (unsigned hz : {30, 144, 180, 240, 0}) {
        trace test{};
        bool ok = false;
        auto counts = madi::bench::count([&] { ok = playback(hz, test); });
        madi::REQUIRE!(counts && counts->allocations==0 && ok);
        madi::EXPECT!(test==ref);
        madi::EXPECT!(simulate(test)==expected);
    }
}
[[=madi::Suite{"input", "invalid device, clock and quiet catch-up ticks"}]] void quiet() {
    timeline<2> stopped(0, 60);
    madi::EXPECT!(stopped.next<packet>(1) == std::unexpected(error::invalid_clock));
    timeline<2> q(120, 60);
    madi::EXPECT!(q.push({0, 4, 1, 0}) == std::unexpected(error::invalid_device));
    madi::EXPECT!(q.push({0, 0, 0, 0}) == std::unexpected(error::invalid_device));
    madi::REQUIRE!(q.push({2, 0, 1, 8}).has_value());
    madi::EXPECT!(q.next<packet>(1) == std::unexpected(error::early));
    auto first = q.next<packet>(6);
    madi::REQUIRE!(first && first->held == 8 && first->pressed == 8);
    for (unsigned i = 0; i < 2; ++i) {
        auto next = q.next<packet>(6);
        madi::REQUIRE!(next && next->held == 8 && !next->pressed && !next->released);
    }
    madi::EXPECT!(q.next<packet>(6) == std::unexpected(error::early));
}
[[=madi::Suite{"input", "full queue and invalid timestamps preserve pending events"}]] void overflow() {
    timeline<2> q(120, 60);
    madi::REQUIRE!(q.push({1,0,1,3}).has_value());
    madi::EXPECT!(q.push({0,0,1,0})==std::unexpected(error::unordered));
    madi::REQUIRE!(q.push({2,1,1,4}).has_value());
    madi::EXPECT!(q.push({3,1,1,0})==std::unexpected(error::full));
    auto p = q.next<packet>(2);
    madi::REQUIRE!(p && p->held==7);
    madi::EXPECT!(q.push({2,0,1,0})==std::unexpected(error::late));
    madi::REQUIRE!(q.push({3,1,1,0}).has_value());
    auto next = q.next<packet>(4);
    madi::EXPECT!(next && next->released==4 && next->held==3);
}
[[=madi::Suite{"input","offline deadlines replay edges exactly across a 200 ms hitch"}]]
void offline(){
    namespace ref=mojo::reference;
    using host=sunna::host<sunna::null_endpoint>;
    constexpr sunna::session_config cfg{.max_players=2,.cadence={60,1},.retain_debt=true};
    constexpr auto settings=sunna::offline_host_config<session_game>(cfg);
    static_assert(settings.has_value());
    auto h=host::open(sunna::null_endpoint{},*settings);
    madi::REQUIRE!(h);
    auto server=sunna::server_session<session_game,host>::open(*h,cfg);
    madi::REQUIRE!(server&&server->attach_local_player());
    ref::sample neutral{255,255,128,128,128,128},cross=neutral;
    cross[1]=191;
    ref::run runs[]{{0,6,neutral},{6,3,cross},{9,3,neutral}};
    ref::replay source{runs};
    bool valid=true;
    auto update=[&](sunna::usec now){
        return server->update_with_inputs(now,[](const auto&)noexcept{},
            [&](unsigned,sunna::tick t,sunna::usec deadline)noexcept{
                auto next=source.take(t);
                valid&=next.has_value()&&deadline.count()==t*1000000ull/60;
                return next.value_or(packet{});
            });
    };
    madi::REQUIRE!(update(sunna::usec{0})==0);
    madi::REQUIRE!(update(sunna::usec{200000})==8);
    madi::REQUIRE!(update(sunna::usec{200000})==4);
    madi::REQUIRE!(valid&&server->status()&&source.runs.empty()&&!source.take(13));
    for(unsigned t=1;t<=12;++t){
        auto in=server->inputs_at(t);
        madi::REQUIRE!(in);
        auto p=(*in)[0];
        madi::EXPECT!(p.pressed==(t==7?16384u:0u)&&p.released==(t==10?16384u:0u));
    }
}
[[=madi::Suite{"input","keyboard takes one stick and shares held buttons"}]]
void bindings(){
    mojo::keyboard_mask keys{};
    keys.set('A');keys.set('D');keys.set('W');keys.set(32);
    packet pad{.held=16384,.axes={4,6,70,82}};
    auto p=mojo::merge(pad,keys,16384);
    madi::EXPECT!(p.held==16384&&!p.pressed&&!p.released);
    madi::EXPECT!(p.axes[0]==128&&p.axes[1]==0&&p.axes[2]==70&&p.axes[3]==82);
    keys.clear();
    keys.set('X');keys.set(8);keys.set('I');keys.set('J');keys.set('K');keys.set('L');keys.set('E');
    madi::EXPECT!(mojo::merge({},keys,0,mojo::context::infuser).held==16384);
    madi::EXPECT!(mojo::merge({},keys,0,mojo::context::menu).held==0);
    madi::EXPECT!(mojo::merge({},keys,0).held==0u);
    keys.clear();
    p=mojo::merge(pad,keys,p.held);
    madi::EXPECT!(p.axes==pad.axes&&!p.released);
    madi::EXPECT!(mojo::merge({},keys,p.held).released==16384);
}
[[=madi::Suite{"input","recording alignment preserves pressure and ignores the second port"}]]
void movie(){
    namespace ref=mojo::reference;
    std::array<std::byte,570+4*36> data{};
    data[0]=std::byte{1};data[561]=std::byte{4};
    for(unsigned i=0;i<4;++i){
        ref::sample pad{255,255,128,128,128,128};
        if(i==3){pad[1]=191;pad[4]=255;pad[12]=110;}
        std::memcpy(data.data()+570+36*i,pad.data(),18);
    }
    data[570+72+18]=std::byte{42};
    auto frames=ref::frame_map("0 2\r\n3");
    madi::REQUIRE!(frames);
    auto runs=ref::convert(data,*frames);
    madi::REQUIRE!(runs&&runs->size()==2&&runs->front().length==2&&runs->back().tick==2);
    auto p=ref::packet(runs->back().data,0);
    madi::EXPECT!(p.pressed==16384&&p.axes[0]==255&&runs->back().data[12]==110);
    madi::EXPECT!(!ref::frame_map("0 1x")&&!ref::convert(std::span(data).first(569),*frames));
    (*frames)[1]=3;
    madi::EXPECT!(!ref::convert(data,*frames));
    data[561]=std::byte{5};
    madi::EXPECT!(!ref::convert(data,*frames));
}
}
