import std;
import hoshino;
import norma;
import norma_fixtures;
import mojo.assets;
import mojo.audio_assets;
import madi.bench;
import mojo.stage;
import mojo.effects;
import mojo.coop;
import mojo.input;
import sunna;
import mojo.routes;
import mojo.traffic;
import mojo.projection;
import mojo.layout_bench;
import mojo.replay;
#ifdef MOJO_RENDER
import mojo.online;
import mojo.pack_bench;
import mojo.live;
import nangong;
import mojo.render;
import mojo.lobby;
import mojo.debug;
import rio;
#endif

// 134 reports cover one 60 Hz interval at 8 kHz.
struct raw_fixture {
    std::array<int,134> delta{};
    raw_fixture() {for(unsigned i=0;i<delta.size();++i) delta[i]=int(i%7)-3;}
};
[[=madi::bench::Benchmark{"input","mouse-8000hz"}]] void raw_input(raw_fixture &f) {
    mojo::input_packet pad{};
    for(auto x:f.delta) mojo::pc::motion(pad,x,-x,0,10,false);
    madi::bench::do_not_optimize!(pad);
}

#ifdef MOJO_RENDER
struct options_fixture {
    mojo::debug::selector draw;
    mojo::live::menu menu;
    mojo::pc::interface hits;
    options_fixture() {
        unsigned width{},height{};
        std::vector<std::byte> pixels;
        if(!draw.atlas(width,height,pixels)) {
            std::println("Options font atlas unavailable");
            std::exit(1);
        }
        menu.open_options();
    }
};
[[=madi::bench::Benchmark{"hud","options"}]] void options(options_fixture &f) {
    auto &d=f.draw;
    d.commands.clear();d.panels.clear();
    d.storage->vertices.clear();d.storage->indices.clear();
    f.hits.begin(1,2560,1440,1,1);
    mojo::ui::draw_options(d,f.menu,2560,1440,1.f/180,&f.hits);
    madi::bench::do_not_optimize!(d.storage->vertices);
    madi::bench::do_not_optimize!(f.hits);
}
struct capture_fixture {
    std::unique_ptr<mojo::live::input> stream=std::make_unique<mojo::live::input>(false);
    std::uint64_t time{};
    capture_fixture() {stream->mode=mojo::context::play;}
};
[[=madi::bench::Benchmark{"input","sample-8000hz"}]] void sample_input(capture_fixture &f) {
    for(int i=0;i<134;++i)
        if(!f.stream->raw.gameplay.push({.time=++f.time,.type=nangong::input_kind::mouse,.x=i%7-3,.y=1})) return;
    auto preview=f.stream->pending(f.time,{});
    auto packet=f.stream->collect(f.time,0);
    madi::bench::do_not_optimize!(preview);
    madi::bench::do_not_optimize!(packet);
}
#endif

struct font_fixture {
    mojo::effects::font_metrics metrics{};
    std::array<char, 96> label{};
    font_fixture() {
        for (unsigned i = 0; i < label.size(); ++i) {
            label[i] = char(32 + i);
            metrics.letters[i].w = 10;
        }
        metrics.travel.fill(8);
    }
};
[[=madi::bench::Benchmark{"hud", "paired-bytes"}]] void paired_bytes(font_fixture &f) {
    float x = 0;
    char previous = 0;
    for (auto ch : f.label) {
        ch = char(f.metrics.index(ch) + 32);
        if (previous) x += float(f.metrics.advance(previous, ch)) * .88f;
        previous = ch;
        auto glyph = f.metrics.letters[f.metrics.index(ch)];
        if (ch != ' ') {
            madi::bench::do_not_optimize!(x);
            madi::bench::do_not_optimize!(glyph);
        }
    }
}
[[=madi::bench::Benchmark{"hud", "cached-index"}]] void cached_index(font_fixture &f) {
    f.metrics.layout({f.label.data(), f.label.size()}, 0, .88f, [](float x, auto glyph) noexcept {
        madi::bench::do_not_optimize!(x);
        madi::bench::do_not_optimize!(glyph);
    });
}

struct stage_fixture {
    mojo::sim::board stage{};
    stage_fixture(){
        stage.stages[0].layout.initial={0,0,50};
        auto &floor=stage.stages[0].ground_contacts;
        floor.radius_squared=10000;
        mojo::stage::face f{};
        f.radius_squared=10000;
        f.normal={0,0,1};
        f.corners[0]={-40,-40,0};f.corners[1]={40,-40,0};f.corners[2]={0,40,0};
        floor.faces.push_back(f);
    }
};
[[=madi::bench::Benchmark{"stage","drop-60-ticks"}]] void drop(stage_fixture &f){
    auto w=mojo::sim::start(f.stage);
    mojo::sim::TickEvents e{};
    for(unsigned i=0;i<60;++i){
        mojo::sim::step(w,f.stage,{},e);
        madi::bench::do_not_optimize!(e);
    }
    madi::bench::do_not_optimize!(w);
}

[[=madi::bench::Benchmark{"stage","team-60-ticks"}]] void team_drop(stage_fixture &f){
    using namespace mojo::sim;
    cooperative::state team{};team.level=&f.stage;
    team.begin(start(f.stage),3);
    std::array<mojo::input_packet,players> inputs{};
    for(unsigned i=0;i<60;++i) {
        cooperative::step(team,inputs,i);
        madi::bench::do_not_optimize!(team.events);
    }
    madi::bench::do_not_optimize!(team);
}
[[=madi::bench::Benchmark{"stage","team-snapshot"}]] void team_snapshot(stage_fixture &f) {
    using namespace mojo::sim;
    using layout=sunna::replicated_layout<cooperative::state>;
    cooperative::state team{};team.level=&f.stage;
    team.begin(start(f.stage),3);
    std::array<std::byte,layout::bytes> image{};
    for(unsigned i=0;i<60;++i) {
        layout::save(team,image);madi::bench::do_not_optimize!(image);
        layout::load(team,image);madi::bench::do_not_optimize!(team);
    }
}

#ifdef MOJO_RENDER
// Co-op deviation: measure the production input path separately from the simulation fixture.
[[=madi::bench::Benchmark{"stage","online-60-ticks"}]] void online_ticks(stage_fixture &f) {
    mojo::online::pose s{};s.level=&f.stage;
    s.begin(mojo::sim::start(f.stage),3);
    std::array<mojo::online::intent,2> inputs{};
    for(auto &p:inputs) p.generation=s.generation;
    for(unsigned i=0;i<60;++i) {
        mojo::online::game::step(s,inputs,i);
        madi::bench::do_not_optimize!(s);
    }
}
[[=madi::bench::Benchmark{"stage","online-recovery"}]] void recovery(stage_fixture &f) {
    using L=sunna::replicated_layout<mojo::online::pose>;
    mojo::online::pose s{};s.level=&f.stage;
    s.begin(mojo::sim::start(f.stage),3);
    std::array<std::byte,L::bytes> zero{},image{};
    std::array<std::byte,hoshino::delta::sparse_bound(L::bytes)> delta{};
    L::save(s,image);
    auto n=hoshino::delta::sparse_encode(zero,image,delta);
    madi::bench::do_not_optimize!(delta);
    madi::bench::do_not_optimize!(n);
}
[[=madi::bench::Benchmark{"stage","online-snapshot"}]] void online_snapshot(stage_fixture &f) {
    using layout=sunna::replicated_layout<mojo::online::pose>;
    mojo::online::pose team{};team.level=&f.stage;
    team.begin(mojo::sim::start(f.stage),3);
    std::array<std::byte,layout::bytes> image{};
    for(unsigned i=0;i<60;++i) {
        layout::save(team,image);madi::bench::do_not_optimize!(image);
        layout::load(team,image);madi::bench::do_not_optimize!(team);
    }
}

// Co-op deviation: exercise snapshot handoff, one prediction, two particle
// histories and three 180 Hz samples without a surface or an audio device.
struct presentation_fixture : stage_fixture {
    mojo::live::connection link{};
    mojo::render::effect_state base{},visual{};
    mojo::online::frame frame{};
    mojo::online::frame_queue<2> queue;
    presentation_fixture() {
        frame.confirmed.begin(mojo::sim::start(stage),3);
        frame.clock={sunna::usec{0},sunna::usec{16667}};
        frame.count=1;
        frame.suffix[0]=frame.confirmed;
        frame.suffix[0].world.tick=1;
        for(unsigned i=0;i<60;++i) base.advance_team(frame.confirmed,0,stage,i,false);
    }
};
struct full_presentation : presentation_fixture {
    mojo::render::effect_history history{base};
    full_presentation() {
        history.saved.star_fx.resize(9);
        visual=history.saved;
    }
};
[[=madi::bench::Benchmark{"stage","populated-presentation"}]] void populated(full_presentation &f) {
    f.queue.push_one(f.frame);
    f.queue.pop(f.link.frame);
    auto &base=f.history.begin(f.visual,false);
    base.advance_team(f.link.frame.confirmed,0,f.stage,0,false);
    f.history.present(f.visual,1);
    f.visual.advance_team(f.link.frame.at(1),0,f.stage,1,false);
    madi::bench::do_not_optimize!(f.history.saved);
    madi::bench::do_not_optimize!(f.visual);
}
[[=madi::bench::Benchmark{"stage","team-presentation"}]] void presentation(presentation_fixture &f) {
    f.queue.push_one(f.frame);
    f.queue.pop(f.link.frame);
    mojo::sim::World a{},b{};
    f.link.present(f.link.frame,a,b,false);
    f.visual.copy_campaign(f.base);
    f.visual.advance_team(f.link.frame.at(1),0,f.stage,1,false);
    for(unsigned i=0;i<3;++i) {
        auto t=f.link.clock.alpha(sunna::usec{i*5556});
        auto x=std::lerp(a.position.x,b.position.x,t);
        madi::bench::do_not_optimize!(x);
    }
    madi::bench::do_not_optimize!(f.visual);
    madi::bench::do_not_optimize!(f.link.other);
}
#endif

// Same board, inputs and event consumption. Isolate the former byte-image
// boundary from the reflected World's in-place step.
[[=madi::bench::Benchmark{"stage", "snapshot-copy"}]] void copied_snapshot(stage_fixture &f) {
    using namespace mojo::sim;
    auto image = std::bit_cast<solo::image>(start(f.stage));
    TickEvents events{};
    for (unsigned i = 0; i < 60; ++i) {
        auto world = std::bit_cast<World>(image);
        step(world, f.stage, {}, events);
        image = std::bit_cast<solo::image>(world);
        madi::bench::do_not_optimize!(events);
    }
    madi::bench::do_not_optimize!(image);
}
[[=madi::bench::Benchmark{"stage", "snapshot-direct"}]] void direct_snapshot(stage_fixture &f) {
    using namespace mojo::sim;
    auto state = solo::initial(f.stage);
    constexpr mojo::input_packet inputs[1]{};
    for (unsigned i = 0; i < 60; ++i) {
        solo::step(state, inputs, sunna::tick{i});
        madi::bench::do_not_optimize!(state.events);
    }
    madi::bench::do_not_optimize!(state.world);
}

[[=madi::bench::Benchmark{"assets", "decode-overlap"}]] void decode_overlap() {
    std::array<std::byte, 9> data{std::byte{128}, {},           {}, {}, std::byte{129}, std::byte{65},
                                  std::byte{127}, std::byte{1}, {}};
    std::array<std::byte, 128> out{};
    auto result = mojo::rez::expand(data, out, 128);
    madi::bench::do_not_optimize!(result);
    madi::bench::do_not_optimize!(out);
}
[[=madi::bench::Benchmark{"assets", "rgba8-64x64"}]] void rgba8() {
    static std::array<std::byte, 64 * 64 * 4> data{};
    std::array<std::byte, 64 * 64 * 4> out;
    mojo::assets::Texture tex{64, 64, 256, 0, 0, data, {}};
    auto result = tex.rgba8(out);
    madi::bench::do_not_optimize!(result);
    madi::bench::do_not_optimize!(out);
}
struct pair_read {
    fixtures::data raw = fixtures::raw(fixtures::data(65536, std::byte{1}), 2);
    norma::result<norma::disc> disc = norma::disc::from(norma::source(raw), norma::layout::mode2);
    std::array<std::byte, 65536> pair{};
    std::array<std::byte, 32 * 2352> scratch{};
};
[[=madi::bench::Benchmark{"audio", "standard-read"}]] void standard(pair_read &f) {
    norma::reader_stats stats{};
    auto ok = f.disc->read_logical(0, f.pair, &stats);
    madi::bench::do_not_optimize!(ok);
    madi::bench::do_not_optimize!(f.pair);
}
[[=madi::bench::Benchmark{"audio", "gather-read"}]] void gather(pair_read &f) {
    norma::reader_stats stats{};
    auto ok = f.disc->gather(0, f.pair, f.scratch, stats);
    madi::bench::do_not_optimize!(ok);
    madi::bench::do_not_optimize!(f.pair);
}
struct input_batch {
    using sample_type=mojo::traffic::G::input;
    std::array<sample_type,8> samples{},decoded{};
    std::array<std::byte,sizeof(samples)> buffer{};
    input_batch() {
        for(unsigned i=0;i<8;++i) samples[i]=mojo::traffic::sample({},i,1,3);
    }
};
[[=madi::bench::Benchmark{"wire","raw eight"}]] void raw_eight(input_batch &f) {
    std::memcpy(f.buffer.data(),f.samples.data(),sizeof f.samples);
    madi::bench::do_not_optimize!(f.buffer);
    std::memcpy(f.decoded.data(),f.buffer.data(),sizeof f.decoded);
    madi::bench::do_not_optimize!(f.decoded);
}
[[=madi::bench::Benchmark{"wire","packed eight"},=madi::bench::relative{"wire/raw eight"}]]
void packed_eight(input_batch &f) {
    std::memcpy(f.buffer.data(),&f.samples[0].generation,4);
    for(unsigned i=0;i<8;++i) mojo::traffic::compact(f.samples[i].pad,false,f.buffer.data()+4+9*i);
    madi::bench::do_not_optimize!(f.buffer);
    unsigned gen{}; std::memcpy(&gen,f.buffer.data(),4);
    for(unsigned i=0;i<8;++i) f.decoded[i]={mojo::traffic::expand(f.buffer.data()+4+9*i,false),gen};
    madi::bench::do_not_optimize!(f.decoded);
}
[[=madi::bench::Benchmark{"wire","tagged eight"},=madi::bench::relative{"wire/raw eight"}]]
void tagged_eight(input_batch &f) {
    using codec=mojo::traffic::compact_game;
    auto bytes=[&](unsigned i) {return std::span(f.buffer).subspan(i*codec::normal_bytes,codec::normal_bytes);};
    for(unsigned i=0;i<8;++i) codec::write_wire(bytes(i),f.samples[i],nullptr);
    madi::bench::do_not_optimize!(f.buffer);
    bool ok=true;
    for(unsigned i=0;i<8;++i) ok &= codec::read_wire(bytes(i),f.decoded[i]);
    madi::bench::do_not_optimize!(ok);
    madi::bench::do_not_optimize!(f.decoded);
}
consteval {
    madi::bench::build_runner({.commands={
#ifdef MOJO_RENDER
                                       {"--pack-cost",^^mojo::pack_bench::cost},
                                       {"--pack-parity",^^mojo::pack_bench::parity},
#endif
                                       {"--layout-cost",^^mojo::layout_bench::run},
                                       {"--review-cost",^^mojo::layout_bench::review_cost},
                                       {"--traffic",^^mojo::traffic::routes},
                                       {"--traffic-cost",^^mojo::traffic::traffic_cost},
                                       {"--replay-models",^^mojo::traffic::replay_models},
                                       {"--projection",^^mojo::traffic::projection}}});
}
