export module reisa_tests.sunna;
import std;
import madi;
import hoshino;
import reisa;
import reisa.sunna;
import sunna;

namespace reisa_tests::sunna_detail {
struct [[=reisa::replicated{}, =reisa::track_changes{}]] Pos {
    std::int32_t x, y;
};
struct [[=reisa::replicated{}]] Vel {
    std::int32_t dx, dy;
};
struct [[=reisa::replicated{}]] Life {
    std::uint32_t ticks;
};
struct [[=reisa::replicated{}, =reisa::sparse_set{}]] Owner {
    std::uint32_t slot;
};
struct [[=reisa::replicated{}]] Bullet {};
struct Sprite { // local: never in the image
    float frame;
};
using World = reisa::world<reisa::schema<Pos, Vel, Life, Owner, Bullet, Sprite, reisa::capacity<256>>>;

struct [[=sunna::wire{}]] pad {
    std::int8_t dx, dy;
    std::uint8_t fire, reserved;
};

struct sim {
    static constexpr auto disclosure = ::sunna::input_disclosure::shared;
    using input = pad;
    static void step(World &w, std::span<const pad> in, sunna::tick t) noexcept {
        w.query<reisa::write<Pos>, reisa::read<Vel>>().each([](Pos &p, const Vel &v) {
            p.x += v.dx;
            p.y += v.dy;
        });
        std::array<reisa::entity, 256> dead;
        std::uint32_t n = 0;
        w.query<reisa::write<Life>>().each([&](reisa::entity e, Life &l) {
            if (--l.ticks == 0)
                dead[n++] = e;
        });
        // By index, so every peer frees slots in the same order (row order is not replicated).
        std::ranges::sort(std::span{dead}.first(n),
                          [](reisa::entity a, reisa::entity b) { return a.index() < b.index(); });
        for (std::uint32_t k = 0; k < n; ++k)
            (void)w.destroy(dead[k]);
        for (std::uint32_t i = 0; i < in.size(); ++i)
            if (in[i].fire != 0)
                (void)w.spawn(Pos{static_cast<std::int32_t>(i) * 10, 0}, Vel{in[i].dx, in[i].dy}, Life{20 + t % 5}, Bullet{},
                              Owner{i});
    }
};
using game = reisa::replicated_game<World, sim, reisa::local_only<Sprite>>;
using state = game::state;
using layout = sunna::replicated_layout<state>;
static_assert(sunna::game<game>);

inline World open_world() { return std::move(*World::open({.max_tables = 32})); }
inline sunna::hash128 hash_of(const state &s) {
    std::array<std::byte, layout::bytes> flat{};
    layout::save(s, flat);
    return sunna::state_hash128(flat);
}

using sunna::tick;
using sunna::usec;
using host_t = sunna::host<sunna::bus_endpoint>;
using server_t = sunna::server_session<game, host_t>;
using client_t = sunna::client_session<game, host_t>;
constexpr auto fingerprint = sunna::session_fingerprint<game>();
constexpr sunna::host_config server_config = [] {
    sunna::host_config c{.fingerprint = fingerprint};
    c.peer.unreliable_queue_bytes = sunna::budget_for<game>().server_queue_bytes;
    return c;
}();
constexpr sunna::host_config client_config = [] {
    sunna::host_config c{.fingerprint = fingerprint};
    c.accept_incoming = false;
    return c;
}();

inline pad script(std::uint32_t player, tick t, bool quiet) noexcept {
    if (quiet)
        return pad{1, 0, 0, 0};
    std::uint64_t h = (std::uint64_t{player} << 32 | t / 5) * 0x9E3779B97F4A7C15ull;
    h ^= h >> 29;
    return pad{static_cast<std::int8_t>(int(h & 7) - 3), static_cast<std::int8_t>(int(h >> 3 & 7) - 3),
               static_cast<std::uint8_t>((h >> 6 & 3) == 0), 0};
}

struct staged_sim : sim {
    static reisa::result<void> reconstruct(World &w,tick t) noexcept {
        w.query<reisa::write<Sprite>>().each([&](Sprite &s) noexcept { s.frame=float(t); });
        return {};
    }
};
using staged_game=reisa::replicated_game<World,staged_sim,reisa::local_only<>,reisa::reconstructed<Sprite>>;
template<bool Staged=false> struct network {
    using Client=std::conditional_t<Staged,
        sunna::client_session<staged_game,host_t,staged_game::staged_replay>,client_t>;
    std::array<World,2> scratch{open_world(),open_world()};
    sunna::memory_bus bus;
    World server_world = open_world();
    std::array<World, 2> client_worlds{open_world(), open_world()};
    std::optional<host_t> server_host;
    std::vector<host_t> client_hosts;
    std::optional<server_t> server;
    std::vector<Client> clients;
    bool quiet = false;

    explicit network(const sunna::link_profile &link, bool diagnostics=true) : bus(sunna::bus_config{.seed = 7, .link = link}) {
        client_hosts.reserve(2);
        clients.reserve(2);
        server_host.emplace(*bus.attach().and_then([](sunna::bus_endpoint e) { return host_t::open(e, server_config); }));
        server.emplace(*server_t::open_with(*server_host, {}, game::fill(server_world)));
        for (std::size_t i = 0; i < 2; ++i) {
            client_hosts.push_back(*bus.attach().and_then([](sunna::bus_endpoint e) { return host_t::open(e, client_config); }));
            const auto id = client_hosts.back().connect(server_host->endpoint().local_address(), bus.now());
            sunna::session_config cfg{.prediction_diagnostics=diagnostics};
            if constexpr(Staged)
                clients.push_back(*Client::open_with(client_hosts.back(),*id,cfg,game::fill(client_worlds[i]),{scratch[i]}));
            else clients.push_back(*Client::open(client_hosts.back(),*id,cfg,*game::bind(client_worlds[i])));
        }
    }
    void step(usec delta=usec{1000}) {
        auto any = [](const auto &) noexcept {};
        (void)server->update(bus.now(), any);
        for (auto &c : clients) {
            c.submit(script(c.slot(), c.current_tick() + 1, quiet));
            (void)c.update(bus.now(), any);
        }
        bus.advance(delta);
    }
};
using net=network<>;
}

export namespace reisa_tests::sunna_bridge {
using namespace reisa_tests::sunna_detail;
struct [[=reisa::resource{},=reisa::replicated{}]] Round { unsigned tick, rng; };
struct [[=reisa::relation{3}]] Tree {};
struct Link { reisa::entity parent; };
[[=madi::Suite{"sunna","preflight hierarchy and revision cursors across generation changes"}]]
void hierarchy() {
    using W=reisa::world<reisa::schema<Link,Tree,reisa::capacity<8>>>;
    auto w=std::move(*W::open({}));
    auto a=*w.spawn(Link{}), b=*w.spawn(Link{a}), c=*w.spawn(Link{b});
    auto rebuild=[&]{return reisa::rebuild_parents<Tree,Link>(w);};
    madi::REQUIRE!(rebuild().has_value());
    madi::EXPECT!(w.parent<Tree>(c)==b);
    auto d=*w.spawn(Link{c});
    madi::EXPECT!(!rebuild() && w.parent<Tree>(c)==b && w.parent<Tree>(d).is_null());
    madi::REQUIRE!(w.destroy(d).has_value());
    madi::REQUIRE!(w.set(a,Link{b}).has_value());
    madi::EXPECT!(!rebuild() && w.parent<Tree>(a).is_null());
    madi::REQUIRE!(w.destroy(a).has_value());
    auto fresh=*w.spawn(Link{});
    madi::EXPECT!(!rebuild() && w.parent<Tree>(c)==b);
    reisa::revision_cursor cursor{};
    madi::EXPECT!(cursor.consume(a,~0u) && cursor.consume(a,0) && !cursor.consume(a,0) && cursor.consume(fresh,0));
}
struct Brain { unsigned state; };
using Arena=reisa::world<reisa::schema<Brain,Round,reisa::capacity<8>>>;
struct Hand {
    using value=unsigned;
    using stream=sunna::stream_policy<sunna::trigger::changed,sunna::delivery::ordered,sunna::retention::required,1,true>;
    static bool visible(const Arena& w,unsigned peer,reisa::entity e) noexcept {
        return w.get<Brain>(e)->state/100==peer;
    }
    static unsigned project(const Arena& w,unsigned,reisa::entity e) noexcept {
        return w.get<Brain>(e)->state%100;
    }
};
[[=madi::Suite{"sunna","card projections filter before binding, retry and retire in generation order"}]]
void hands() {
    auto w=std::move(*Arena::open({}));
    auto a=*w.spawn(Brain{142}), b=*w.spawn(Brain{223});
    std::array ids{b,a,b};
    reisa::projection_bridge<Arena,Hand,1> first(1),second(2);
    using msg=sunna::state_update<unsigned,Hand::stream>;
    msg packet{};
    unsigned binds=0,retires=0;
    bool blocked=false;
    auto retire=[&](sunna::stream_key) noexcept -> sunna::result<void> {++retires;return {};};
    auto send=[&](const msg& m) noexcept -> sunna::result<void> {
        if(blocked) return std::unexpected(sunna::error::backpressure);
        static_assert(sizeof(msg)==20);
        std::array<std::byte,20> bytes{};
        sunna::writer(bytes).put(m)??;
        sunna::reader(bytes).read(packet)??;
        ++binds;
        return {};
    };
    auto push=[&](auto& peer){return peer.publish(w,1,ids,retire,send,send);};
    madi::REQUIRE!(push(first) && packet.value==42 && packet.key.slot==a.index());
    auto old=packet;
    madi::REQUIRE!(push(second) && packet.value==23 && packet.key.slot==b.index());
    madi::REQUIRE!(w.set(a,Brain{244}) && w.set(b,Brain{155}));
    blocked=true;
    madi::EXPECT!(!push(first) && retires==1 && first.size()==0);
    blocked=false;
    madi::REQUIRE!(push(first) && packet.value==55 && packet.sequence==2);
    madi::REQUIRE!(push(second) && packet.value==44 && retires==2);
    madi::REQUIRE!(w.set(a,Brain{166}));
    madi::EXPECT!(push(first) && first.truncated() && first.size()==1 && packet.value==66);
    madi::REQUIRE!(w.set(b,Brain{223}));
    madi::REQUIRE!(push(first) && packet.value==66);
    sunna::stream_receiver<unsigned,Hand::stream,8> receiver;
    auto apply=[](auto) noexcept -> sunna::result<void> {return {};};
    madi::REQUIRE!(receiver.bind(packet.key) && *receiver.accept(packet,apply));
    madi::EXPECT!(!*receiver.accept(old,apply));
    first.invalidate();
    madi::REQUIRE!(push(first) && binds==6);
    madi::REQUIRE!(w.destroy(a).has_value());
    ids[0]=*w.spawn(Brain{177});
    madi::REQUIRE!(push(first) && packet.value==77 && packet.key!=old.key && retires==4);
    // Fresh connection starts without any prior view, even at the same tick.
    decltype(first) reconnect(1);
    madi::REQUIRE!(push(reconnect) && packet.sequence==1 && packet.value==77);
    auto current=ids[0];
    madi::REQUIRE!(w.set(current,Brain{188}).has_value());
    blocked=true;
    madi::EXPECT!(!push(reconnect));
    // A pending public change must disappear when the entity becomes private.
    madi::REQUIRE!(w.set(current,Brain{299}).has_value());
    blocked=false;
    auto before=binds;
    madi::EXPECT!(push(reconnect) && reconnect.size()==0 && binds==before && retires==5);
}
struct Motion : Hand {
    using stream=sunna::stream_policy<sunna::trigger::every_tick,sunna::delivery::replaceable,sunna::retention::refreshed>;
};
[[=madi::Suite{"sunna","one-slot projection budget drains binds and rotates unsent motion"}]]
void pressure() {
    auto w=std::move(*Arena::open({}));
    auto a=*w.spawn(Brain{101}),b=*w.spawn(Brain{102}),c=*w.spawn(Brain{103});
    std::array candidates{c,b,a};
    reisa::projection_bridge<Arena,Motion,3> peer(1);
    unsigned value=0;
    auto retire=[](sunna::stream_key) noexcept -> sunna::result<void> {return {};};
    auto send=[&](const sunna::state_update<unsigned,Motion::stream>& m) noexcept -> sunna::result<void> {
        if(value) return std::unexpected(sunna::error::backpressure);
        value=m.value;
        return {};
    };
    for(unsigned t=0;t<9;++t) {
        value=0;
        auto result=peer.publish(w,t,candidates,retire,send,send);
        madi::REQUIRE!(!result && result.error()==sunna::error::backpressure);
        madi::EXPECT!(value==t%3+1);
    }
}
struct Ranked : Motion {
    static unsigned priority(const Arena& w,unsigned peer,reisa::entity e) noexcept {return project(w,peer,e);}
    static unsigned period(const Arena&,unsigned,reisa::entity) noexcept {return 3;}
};
[[=madi::Suite{"sunna","crowded views rank before throttling and ignore duplicate candidates"}]]
void crowded() {
    auto w=std::move(*Arena::open({}));
    auto a=*w.spawn(Brain{101}),b=*w.spawn(Brain{111}),c=*w.spawn(Brain{190});
    std::array candidates{a,b,b,c,a,c};
    reisa::projection_bridge<Arena,Ranked,1> peer(1);
    unsigned sent=0,value=0;
    auto retire=[](sunna::stream_key) noexcept -> sunna::result<void> {return {};};
    auto send=[&](auto m) noexcept -> sunna::result<void> {++sent;value=m.value;return {};};
    for(unsigned t=1;t<=4;++t)
        madi::REQUIRE!(peer.publish(w,t,candidates,retire,send,send).has_value());
    madi::EXPECT!(peer.truncated() && peer.size()==1 && sent==2 && value==90);
}
struct Turns {
    using input=unsigned;
    static void advance(Arena& w,const std::array<unsigned,2>& in,std::uint64_t) noexcept {
        w.resource<Round>().rng=w.resource<Round>().rng*37+in[0]+7*in[1];
    }
};
[[=madi::Suite{"sunna","move-only world lockstep and speculative suffix restore agree"}]]
void turns() {
    auto a=std::move(*Arena::open({})),b=std::move(*Arena::open({})),c=std::move(*Arena::open({}));
    using Host=reisa::world_turns<Arena,Turns,2>;
    using Peer=reisa::world_turns<Arena,Turns,2,2>;
    auto n=reisa::state_size(a)+1024;
    auto host=Host::open(a,n),follower=Host::open(c,n);
    auto peer=Peer::open(b,n);
    madi::REQUIRE!(host && peer && follower);
    for(unsigned i=0;i<10000;i+=2) {
        auto x=host->confirm({i,4}),y=host->confirm({i+1,9});
        madi::REQUIRE!(x && y && peer->predict({i,0}) && peer->predict(y->commands));
        madi::REQUIRE!(!peer->predict({}) && peer->reconcile(*x)==2 && peer->reconcile(*y)==0);
        madi::REQUIRE!(follower->reconcile(*x) && follower->reconcile(*y));
    }
    madi::EXPECT!(reisa::world_hash(a)==reisa::world_hash(b) && reisa::world_hash(b)==reisa::world_hash(c));
    auto bad=*host->confirm({1,1});
    ++bad.digest;
    madi::EXPECT!(!peer->reconcile(bad) && reisa::world_hash(b)==reisa::world_hash(c));
}
struct Cache { unsigned scale,sample; };
struct ContextSim {
    static constexpr auto disclosure=::sunna::input_disclosure::shared;
    using input=pad;
    static reisa::result<void> reset_context(Arena& w,Cache& c,::sunna::tick) noexcept {
        c.sample=w.resource<Round>().tick;
        return {};
    }
    static void step(Arena& w,std::span<const pad>,::sunna::tick,Cache& c) noexcept {
        c.sample+=c.scale;
        w.resource<Round>().tick=c.sample;
    }
};
[[=madi::Suite{"sunna","context stays outside images and swaps with private worlds"}]]
void contexts() {
    using G=reisa::replicated_game<Arena,ContextSim,reisa::local_only<>,reisa::reconstructed<>,reisa::replicate<Brain>,Cache>;
    using L=sunna::replicated_layout<G::state>;
    static_assert(L::bytes==16+8*8+8+4*8+8);
    auto a=std::move(*Arena::open()),b=std::move(*Arena::open());
    Cache live{3,99},scratch{3,42};
    auto image=*G::bind(a,live),prior=image;
    madi::REQUIRE!(G::step(image,{},1).has_value());
    madi::REQUIRE!(G::forward(image,{},2).has_value());
    G::staged_replay replay{b,&scratch};
    madi::REQUIRE!(replay.run(image,prior,2,5,[](auto){return std::span<const pad>{};}).has_value());
    madi::EXPECT!(image.context==&scratch && prior.context==&scratch && live.sample==6 && scratch.sample==15);
}
struct arena_sim {
    static constexpr auto disclosure=::sunna::input_disclosure::shared;
    using input=pad;
    static void step(Arena& w,std::span<const pad>,::sunna::tick) noexcept {
        auto& round=w.resource<Round>();
        ++round.tick;
        round.rng=round.rng*1664525u+1013904223u;
        w.query<reisa::write<Brain>>().each([&](reisa::entity,Brain& b){ b.state ^= round.rng; });
    }
};
[[=madi::Suite{"sunna","explicit inclusion and singleton survive corrections and staged rewind"}]]
void resource_replay() {
    using G=reisa::replicated_game<Arena,arena_sim,reisa::local_only<>,reisa::reconstructed<>,reisa::replicate<Brain>>;
    auto a=std::move(*Arena::open({})), b=std::move(*Arena::open({}));
    auto id=*a.spawn(Brain{13});
    a.resource<Round>()={0,77};
    auto start=*G::bind(a);
    auto state=start,prior=start;
    for(unsigned t=1;t<=10000;++t) madi::REQUIRE!(G::step(state,{},t).has_value());
    G::staged_replay replay{b};
    madi::REQUIRE!(replay.run(start,prior,0,10000,[](auto){return std::span<const pad>{};}).has_value());
    madi::EXPECT!(b.resource<Round>().tick==10000 && b.resource<Round>().rng==a.resource<Round>().rng);
    madi::EXPECT!(b.get<Brain>(id)->state==a.get<Brain>(id)->state);
    madi::REQUIRE!(G::restore(prior,9999).has_value());
    madi::EXPECT!(b.resource<Round>().tick==9999);
    auto invalid=start;
    invalid.entity_meta[0]=99;
    madi::EXPECT!(!G::restore(invalid,10000) && b.resource<Round>().tick==9999);
}

[[=madi::Suite{"sunna", "staged replay matches both presentation images"}]]
void staged_session() {
    sunna::link_profile link{.loss_ppm=10000,.latency=usec{40000},.jitter=usec{2000},
                             .reorder_ppm=5000,.duplicate_ppm=5000};
    network<false> reference(link,false);
    network<true> candidate(link,false);
    for(unsigned i=0;i<10002;++i) {
        reference.step(usec{16667});
        candidate.step(usec{16667});
        for(unsigned j=0;j<2;++j) {
            auto &a=reference.clients[j];
            auto &b=candidate.clients[j];
            madi::REQUIRE!(a.status() && b.status());
            madi::REQUIRE!(a.current_tick()==b.current_tick() && a.server_tick()==b.server_tick());
            madi::REQUIRE!(hash_of(a.current())==hash_of(b.current()) && hash_of(a.previous())==hash_of(b.previous()));
        }
    }
    madi::EXPECT!(candidate.server->current_tick()>=10000 && candidate.clients[0].stats().resimulated_ticks>0);
    for(auto &client:candidate.clients) {
        state active{};
        madi::REQUIRE!(reisa::save_replica(*client.current().world,active).has_value());
        madi::EXPECT!(hash_of(client.current())==hash_of(active));
    }
}

struct thinking {
    static constexpr auto disclosure = ::sunna::input_disclosure::shared;
    using input =pad;
    static reisa::result<void> reconstruct(World &w,tick t) noexcept {
        auto e=w.at(0);
        return w.has<Sprite>(e)?w.set(e,Sprite{float(t)}):w.insert(e,Sprite{float(t)});
    }
    static reisa::result<void> step(World &w,std::span<const pad> in,tick t) noexcept {
        auto e=w.at(0);
        auto p=w.get<Pos>(e)??;
        auto frame=w.get<Sprite>(e)??;
        auto brain=w.get<Owner>(e)??;
        hoshino::rng rng{std::bit_cast<std::uint64_t>(p)};
        auto stimulus=rng.next_u32()^unsigned(frame.frame)^in[1].fire;
        brain.slot=match (brain.slot) -> unsigned {
            case 0 => stimulus%2;
            case 1 => 1u+stimulus%2;
            case _ => 0u;
        };
        w.set(e,brain)??;
        w.set(e,std::bit_cast<Pos>(rng.state))??;
        sim::step(w,in,t);
        return {};
    }
};
[[=madi::Suite{"sunna","private replay rebuilds AI inputs and preserves the RNG at every depth"}]]
void staged_brain() {
    using brain=reisa::replicated_game<World,thinking,reisa::local_only<>,reisa::reconstructed<Sprite>>;
    for(unsigned depth:{0,1,4,8,16,32}) {
        auto reference=open_world(),live=open_world(),scratch=open_world();
        madi::REQUIRE!(reference.spawn(Pos{42,0},Owner{0}).has_value());
        auto current=*brain::bind(reference),previous=current,next=current;
        next.world=&live;
        auto prior=*brain::bind(live);
        std::array<pad,2> packets{};
        auto inputs=[&](tick t) noexcept {
            packets={script(0,t,false),script(1,t,false)};
            return std::span<const pad>{packets};
        };
        if(!depth) madi::REQUIRE!(brain::restore(current,0).has_value());
        for(tick t=1;t<=depth;++t) {
            previous=current;
            madi::REQUIRE!(brain::step(current,inputs(t),t).has_value());
        }
        brain::staged_replay replay{scratch};
        madi::REQUIRE!(replay.run(next,prior,0,depth,inputs).has_value());
        madi::EXPECT!(hash_of(next)==hash_of(current) && hash_of(prior)==hash_of(previous));
        madi::EXPECT!(next.world->get<Sprite>(next.world->at(0))->frame==
                      reference.get<Sprite>(reference.at(0))->frame);
    }
}

struct fail_sim : staged_sim {
    static reisa::result<void> step(World &w,std::span<const pad> in,tick t) noexcept {
        sim::step(w,in,t);
        if(t==3) return std::unexpected(reisa::error::capacity_exhausted);
        return {};
    }
};
[[=madi::Suite{"sunna", "staged replay discards failed private worlds"}]]
void staged_failure() {
    using failing=reisa::replicated_game<World,fail_sim,reisa::local_only<>,reisa::reconstructed<Sprite>>;
    auto live=open_world(), scratch=open_world();
    auto e=*live.spawn(Pos{},Vel{1,0});
    auto original=*failing::bind(live);
    auto before=reisa::world_hash(live);
    failing::staged_replay replay{scratch};
    auto inputs=[](tick) noexcept {return std::span<const pad>{};};
    auto next=original, prior=original;
    next.entity_meta[1]=257;
    madi::EXPECT!(!replay.run(next,prior,0,0,inputs));
    madi::EXPECT!(reisa::world_hash(live)==before);
    next=original;
    madi::EXPECT!(!replay.run(next,prior,0,5,inputs));
    madi::EXPECT!(reisa::world_hash(live)==before && live.get<Pos>(e)->x==0);
    next=original;
    madi::REQUIRE!(replay.run(next,prior,0,0,inputs).has_value());
    madi::EXPECT!(hash_of(next)==hash_of(original) && hash_of(prior)==hash_of(original));
}

[[=madi::Suite{"sunna", "capacity and fragmented snapshot budgets"}]] void sizing() {
    constexpr auto b = sunna::budget_for<game>();
    static_assert(b.state_bytes == layout::bytes && b.history_bytes == layout::bytes * 32);
    static_assert(b.snapshot_bytes > sunna::input_message_limit);
    // Fragmented images consume reliable slots. Only single-frame updates queue here.
    static_assert(b.server_queue_bytes == 8 * sunna::plan_frames(
        sunna::proto::delivery::sequenced, sunna::input_message_limit).queue_bytes);
    auto p = server_config.peer;
    madi::EXPECT!(sunna::check_budget<game>({}, p, true).has_value());
    --p.unreliable_queue_bytes;
    madi::EXPECT_MATCH!(sunna::check_budget<game>({}, p, true), {.error: sunna::error::capacity_exhausted});
}

[[=madi::Suite{"sunna", "image: members, round trip, local components"}]] void image_round_trip() {
    static_assert(std::meta::nonstatic_data_members_of(^^state, std::meta::access_context::unchecked()).size() ==
                  3 + 5 + 4 + 1); // pool; presence per component; values per non-empty one; world
    static_assert(layout::fields.size() == 12); // every member but `world`
    static_assert(!World::replicated<Sprite> && World::replicated<Owner>);
    static_assert(World::info_of<Bullet>.storage == reisa::backend_kind::table); // a table tag, not a bitset
    auto a = open_world();
    std::vector<reisa::entity> es;
    for (std::int32_t i = 0; i < 40; ++i)
        es.push_back(*a.spawn(Pos{i, -i}, Vel{1, 2}, Life{static_cast<std::uint32_t>(5 + i)}));
    for (std::size_t i = 0; i < es.size(); i += 3)
        madi::REQUIRE!(a.insert(es[i], Owner{static_cast<std::uint32_t>(i)}).has_value());
    for (std::size_t i = 1; i < es.size(); i += 4)
        madi::REQUIRE!(a.insert(es[i], Bullet{}).has_value());
    madi::REQUIRE!(a.insert(es[2], Sprite{1.5f}).has_value());
    for (std::size_t i = 5; i < es.size(); i += 7)
        madi::REQUIRE!(a.destroy(es[i]).has_value());
    state sa = *game::bind(a);
    madi::EXPECT!(sa.world == &a && sa.entity_meta[1] == a.size());

    // A duplicate free slot or invalid generation cannot enter the allocator.
    auto invalid = sa;
    invalid.entity_free[1] = invalid.entity_free[0];
    madi::EXPECT_MATCH!(reisa::load_replica(a, invalid), {.error: reisa::error::invalid_argument});
    for (auto word : {0u, 0x80000000u, 0x81000001u}) {
        invalid = sa;
        invalid.entity_slots[0] = word;
        madi::EXPECT_MATCH!(reisa::load_replica(a, invalid), {.error: reisa::error::invalid_argument});
    }

    // A fresh world loaded from the image saves the same image.
    auto b = open_world();
    madi::REQUIRE!(reisa::load_replica(b, sa).has_value());
    state sb{};
    madi::REQUIRE!(reisa::save_replica(b, sb).has_value());
    madi::EXPECT!(hash_of(sb) == hash_of(sa) && b.size() == a.size());
    madi::EXPECT!(b.get<Pos>(es[9]).value_or(Pos{}).x == 9 && b.has<Owner>(es[9]) && b.has<Bullet>(es[9]));
    madi::EXPECT!(!b.has<Sprite>(es[2]));
    madi::EXPECT!(!b.has<Pos>(es[5])); // destroyed on a: never created on b

    // The pool travels with the image: the next creates take the same slots on both worlds.
    for (int k = 0; k < 6; ++k)
        madi::EXPECT!(*a.spawn(Pos{}) == *b.spawn(Pos{}));

    madi::REQUIRE!(b.insert(es[3], Sprite{2.0f}).has_value());
    madi::REQUIRE!(b.remove<Vel>(es[4]).has_value());
    madi::REQUIRE!(b.insert(es[7], Owner{99}).has_value());
    madi::REQUIRE!(reisa::load_replica(b, sa).has_value());
    madi::REQUIRE!(reisa::save_replica(b, sb).has_value());
    madi::EXPECT!(hash_of(sb) == hash_of(sa));
    madi::EXPECT!(b.get<Sprite>(es[3]).value_or(Sprite{}).frame == 2.0f); // local: kept
    madi::EXPECT!(b.has<Vel>(es[4]) && !b.has<Owner>(es[7]));
}

[[=madi::Suite{"sunna", "invalid replica stops the server before the next tick"}]] void failed_server() {
    auto wrong = std::move(*World::open({.capacity = 32}));
    madi::EXPECT_MATCH!(game::bind(wrong), {.error: reisa::error::invalid_argument});
    net n{{}};
    for (int i = 0; i < 250; ++i) n.step();
    const auto t = n.server->current_tick();
    const auto sent = n.server->stats().snapshots_sent;
    madi::REQUIRE!(t > 0 && sent > 0);
    auto &bad = n.server->state();
    bad.entity_meta[1] = 257;
    const auto before = hash_of(bad);
    const auto world_before = reisa::world_hash(n.server_world);
    for (int i = 0; i < 150; ++i) n.step();
    madi::EXPECT_MATCH!(n.server->status(), {.error: reisa::error::invalid_argument});
    madi::EXPECT!(n.server->current_tick() == t && !n.server->hash_at(t + 1));
    madi::EXPECT!(n.server->stats().snapshots_sent == sent && hash_of(bad) == before);
    madi::EXPECT!(reisa::world_hash(n.server_world) == world_before);
}

[[=madi::Suite{"sunna", "failed client migration leaves published state intact and other peers running"}]]
void failed_client() {
    net n{{}};
    // The first client's workspace can materialize Pos but cannot then add Vel.
    n.client_worlds[0] = std::move(*World::open({.max_tables = 2}));
    madi::REQUIRE!(n.server_world.spawn(Pos{}, Vel{1, 2}).has_value());
    madi::REQUIRE!(reisa::save_replica(n.server_world, n.server->state()).has_value());
    auto &client = n.clients[0];
    const auto before = hash_of(client.current());
    for (int i = 0; i < 500; ++i) n.step();
    madi::EXPECT_MATCH!(client.status(), {.error: reisa::error::capacity_exhausted});
    madi::EXPECT!(!client.ready() && client.current_tick() == 0 && client.server_tick() == 0);
    madi::EXPECT!(client.stats().ticks == 0 && !client.predicted_hash(1));
    madi::EXPECT!(hash_of(client.current()) == before && hash_of(client.previous()) == before);
    madi::EXPECT!(n.server->status() && n.clients[1].ready() && n.clients[1].server_tick() > 10);
}

struct derived_sim : sim {
    static reisa::result<void> reconstruct(World &w, tick t) noexcept {
        return w.set(w.at(0), Sprite{static_cast<float>(t)});
    }
};

[[=madi::Suite{"sunna", "rebuild derived state from the restored tick"}]] void reconstruct() {
    using derived = reisa::replicated_game<World, derived_sim, reisa::local_only<>, reisa::reconstructed<Sprite>>;
    auto w = open_world();
    auto e = *w.spawn(Pos{}, Sprite{99});
    auto s = *derived::bind(w);
    madi::REQUIRE!(derived::step(s, {}, 42).has_value());
    madi::EXPECT!(w.get<Sprite>(e)->frame == 41);
    madi::REQUIRE!(derived::restore(s, 7).has_value());
    madi::EXPECT!(w.get<Sprite>(e)->frame == 7);
    const auto before = reisa::world_hash(w, 0);
    s.[:reisa::replica_layout<World>::member<0>("_present"):][0] |= 2;
    madi::EXPECT_MATCH!(derived::step(s, {}, 8), {.error: reisa::error::invalid_argument});
    madi::EXPECT!(before == reisa::world_hash(w, 0));
}

[[=madi::Suite{"sunna", "word validation rejects holes and padding before mutation"}]]
void replica_masks() {
    using W = reisa::world<reisa::schema<Pos, Vel, reisa::capacity<67>>>;
    auto source = std::move(*W::open({}));
    auto target = std::move(*W::open({}));
    for (unsigned i = 0; i < 66; ++i)
        madi::REQUIRE!(source.spawn(Pos{int(i),0}, Vel{}).has_value());
    madi::REQUIRE!(source.destroy(source.at(63)).has_value());
    reisa::replica_state<W> image{};
    madi::REQUIRE!(reisa::save_replica(source, image).has_value());
    madi::REQUIRE!(reisa::load_replica(target, image).has_value());
    madi::EXPECT!(target.get<Pos>(target.at(64))->x == 64);
    const auto hash = reisa::world_hash(target);
    for (unsigned i : {63u,66u,67u,127u}) {
        auto invalid = image;
        invalid.[:reisa::replica_layout<W>::member<1>("_present"):][i / 64] |= std::uint64_t{1} << (i%64);
        madi::EXPECT_MATCH!(reisa::load_replica(target, invalid), {.error: reisa::error::invalid_argument});
        madi::EXPECT!(hash == reisa::world_hash(target));
    }
}

[[=madi::Suite{"sunna", "dense replica reload overwrites all values and rechecks generation and layout"}]]
void dense_replica() {
    struct [[=reisa::replicated{},=reisa::track_rows{},=reisa::soa{}]] Sample { unsigned x,y; };
    using Rows=reisa::world<reisa::schema<Sample,Owner,reisa::capacity<8>>>;
    auto rows=std::move(*Rows::open({}));
    auto first=*rows.spawn(Sample{1,2},Owner{1});
    auto second=*rows.spawn(Sample{3,4},Owner{2});
    reisa::replica_state<Rows> original{};
    madi::REQUIRE!(reisa::save_replica(rows,original).has_value());
    madi::REQUIRE!(rows.set(first,Sample{7,8}) && rows.set(second,Owner{9}));
    auto dirty=rows.query<reisa::read<Sample>,reisa::changed<Sample>>();
    madi::EXPECT!(dirty.count()==2);
    reisa::replica_restore_stats restored{};
    madi::REQUIRE!(reisa::load_replica(rows,original,reisa::restore_mode::differential,&restored).has_value());
    madi::EXPECT!(dirty.count()==1 && restored.written==2 && rows.get<Owner>(second)->slot==2);
    madi::REQUIRE!(reisa::load_replica(rows,original).has_value());
    madi::EXPECT!(dirty.count()==0);
    using W = reisa::world<reisa::schema<Pos, Vel, Sprite, reisa::capacity<67>>>;
    auto a = std::move(*W::open({}));
    auto b = std::move(*W::open({}));
    for (int i = 0; i < 67; ++i) {
        madi::REQUIRE!(a.spawn(Pos{i,0}, Vel{1,2}).has_value());
        madi::REQUIRE!(b.spawn(Pos{}, Vel{}, Sprite{8}).has_value());
    }
    reisa::replica_state<W> image{};
    madi::REQUIRE!(reisa::save_replica(a, image).has_value());
    const auto old = b.at(65);
    madi::REQUIRE!(reisa::load_replica(b, image).has_value());
    madi::EXPECT!(b.get<Pos>(old)->x == 65 && b.get<Sprite>(old)->frame == 8);
    auto changed = b.query<reisa::read<Pos>,reisa::changed<Pos>>();
    madi::EXPECT!(changed.count()==67 && changed.count()==0);
    reisa::replica_restore_stats stats{};
    madi::REQUIRE!(reisa::load_replica(b,image,reisa::restore_mode::differential,&stats).has_value());
    madi::EXPECT!(changed.count()==0 && stats.unchanged==134 && !stats.written);
    madi::REQUIRE!(b.set(old, Pos{-5,1}).has_value());
    madi::EXPECT!(changed.count()>0);
    madi::REQUIRE!(reisa::load_replica(b,image,reisa::restore_mode::differential,&stats).has_value());
    madi::EXPECT!(stats.written==1 && stats.unchanged==133 && changed.count()>0);
    madi::REQUIRE!(reisa::load_replica(b,image,reisa::restore_mode::replace).has_value());
    madi::EXPECT!(changed.count()==67 && changed.count()==0);
    madi::EXPECT!(b.get<Pos>(old)->x == 65);
    madi::REQUIRE!(b.remove<Vel>(old).has_value());
    madi::REQUIRE!(reisa::load_replica(b, image).has_value());
    madi::EXPECT!(b.get<Vel>(old)->dy == 2);
    madi::REQUIRE!(a.remove<Pos>(old).has_value());
    madi::REQUIRE!(reisa::save_replica(a, image).has_value());
    madi::REQUIRE!(reisa::load_replica(b, image).has_value());
    madi::EXPECT!(!b.has<Pos>(old) && b.has<Sprite>(old));
    madi::REQUIRE!(a.destroy(old).has_value());
    auto next = *a.spawn(Pos{99,1}, Vel{3,4});
    madi::REQUIRE!(next.index() == old.index() && next != old);
    madi::REQUIRE!(reisa::save_replica(a, image).has_value());
    madi::REQUIRE!(reisa::load_replica(b, image).has_value());
    madi::EXPECT!(!b.alive(old) && !b.has<Sprite>(next) && b.get<Pos>(next)->x == 99);
}

[[=madi::Suite{"sunna", "capacity preflight preserves the destination before intermediate moves"}]]
void replica_capacity() {
    auto source = open_world();
    (void)source.spawn(Pos{2,3}, Vel{5,6});
    auto image = *game::bind(source);
    auto w = std::move(*World::open({.max_tables=2}));
    (void)w.spawn();
    const auto before = reisa::world_hash(w);
    madi::EXPECT_MATCH!(reisa::load_replica(w, image), {.error: reisa::error::capacity_exhausted});
    madi::EXPECT!(before == reisa::world_hash(w));
}

[[=madi::Suite{"sunna", "step: load, simulate, save"}]] void game_step() {
    auto w = open_world();
    state s = *game::bind(w);
    const std::array<pad, 2> fire{pad{1, 0, 1, 0}, pad{0, 1, 1, 0}};
    for (tick t = 1; t <= 30; ++t)
        madi::REQUIRE!(game::step(s, fire, t).has_value());
    madi::EXPECT!(w.size() > 0u && s.entity_meta[1] == w.size());
    // Replaying the same inputs on a second world bound to a copy of the first image gives the
    // same image: the step is a function of the image and the inputs.
    auto other = open_world();
    state copy = s;
    copy.world = &other;
    state again = s;
    for (tick t = 31; t <= 60; ++t) {
        madi::REQUIRE!(game::step(again, fire, t).has_value());
        madi::REQUIRE!(game::step(copy, fire, t).has_value());
    }
    madi::EXPECT!(hash_of(copy) == hash_of(again));
    state now{};
    madi::REQUIRE!(reisa::save_replica(w, now).has_value());
    madi::EXPECT!(hash_of(now) == hash_of(again));
}

[[=madi::Suite{"sunna", "clients predict and reconcile with loss and reorder"}]] void reconcile() {
    net n{sunna::link_profile{.loss_ppm = 20'000, .latency = usec{12'000}, .jitter = usec{5'000}, .reorder_ppm = 10'000,
                              .duplicate_ppm = 5'000}};
    for (int i = 0; i < 2'000; ++i)
        n.step();
    for (auto &c : n.clients)
        madi::REQUIRE!(c.ready());
    madi::EXPECT!(n.server->current_tick() > 100u && n.server_world.size() > 0u);
    madi::EXPECT!(n.clients[0].stats().mispredictions + n.clients[1].stats().mispredictions > 0u); // inputs changed under it
    n.quiet = true;
    for (int i = 0; i < 400; ++i)
        n.step();
    std::uint32_t compared = 0, equal = 0;
    for (int i = 0; i < 600; ++i) {
        n.step();
        for (auto &c : n.clients) {
            const tick s = c.server_tick();
            const auto server = n.server->hash_at(s);
            const auto predicted = c.predicted_hash(s);
            if (server && predicted) {
                ++compared;
                equal += *server == *predicted;
            }
        }
    }
    for (auto &c : n.clients) {
        madi::EXPECT!(c.stats().desyncs == 0u);
        madi::EXPECT!(c.stats().resimulated_ticks > 0u);
    }
    madi::EXPECT!(compared > 600u && equal == compared);
    for (std::size_t k = 0; k < 2; ++k) {
        state mine{};
        madi::REQUIRE!(reisa::save_replica(n.client_worlds[k], mine).has_value());
        madi::EXPECT!(hash_of(mine) == hash_of(n.clients[k].current()));
    }
}
}
