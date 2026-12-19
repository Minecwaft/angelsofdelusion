export module mojo.pack_bench;
import std;
import hoshino;
import aria;
import mojo.scene;
import norma;
import mojo.pack;
import mojo.cook;
import mojo.assets;
import mojo.audio_assets;
import mojo.step;
import mojo.input;
import mojo.video;
import madi.bench;

export namespace mojo::pack_bench {
// Run in the isolated fixture directory with only mojo.aod. Exercise actual
// streamed decoders without a window, audio device or any original media.
int cost() {
    using clock=std::chrono::steady_clock;
    auto start=clock::now();
    pack::mounted_pack mounted;
    if(!mounted.mount("mojo.aod")) return 1;
    auto end=clock::now();
    auto &content=std::as_const(mounted.content);
    auto &p=content.data;
    bool valid=false;
    pack::assets_view bound;
    auto counts=madi::bench::count([&]{valid=pack::bind_pack(mounted.file.bytes(),bound);});
    if(!valid || !counts || !counts->allocations_tracked || counts->allocations || counts->frees) return 1;
    auto timing=madi::bench::measure([&]{
        auto ok=pack::bind_pack(mounted.file.bytes(),bound);
        madi::bench::do_not_optimize!(ok);
    });
    if(!timing) return 1;
    std::println("Pack {} bytes   mount {:.3f} ms   bind {:.1f} us   {} allocations",
                 mounted.file.size,std::chrono::duration<double,std::milli>(end-start).count(),
                 timing->ns_per_op/1000,counts->allocations);
    template for(constexpr auto f:pack::sections)
        std::println("{} {}",std::meta::identifier_of(f),p.[:f:].size_bytes());
    auto t=std::ranges::max_element(p.textures,{},[](auto &item){return item.world?item.pixels.count:0u;});
    auto base=t->pixels.slice(p.pixels).first(std::size_t(t->width)*t->height*4);
    std::vector<std::byte> reduced(base.size());
    auto compare=[](std::string_view name,auto scalar,auto vectorized) {
        auto counters=madi::bench::count(vectorized);
        auto pair=madi::bench::measure_pair(scalar,vectorized);
        if(!pair || !counters) return false;
        std::println("{} scalar {:.1f} ns   SIMD {:.1f} ns   {} cycles   {} allocations",name,
                     pair->baseline.ns_per_op,pair->subject.ns_per_op,counters->thread_cycles,counters->allocations);
        return true;
    };
    if(!compare("alpha",[&]{auto a=render::classify<false>(base);madi::bench::do_not_optimize!(a);},
                        [&]{auto a=render::classify(base);madi::bench::do_not_optimize!(a);}) ||
       !compare("mip",[&]{aria::reduce_unorm_reference(base.data(),reduced.data(),t->width,t->height);madi::bench::do_not_optimize!(reduced);},
                      [&]{aria::reduce_unorm(base.data(),reduced.data(),t->width,t->height);madi::bench::do_not_optimize!(reduced);})) return 1;
    for(unsigned i=0;i<p.tracks.size();++i) {
        auto d=content.music(i);
        sound::reader stream(d);
        std::array<sound::sample,8192> scratch;
        std::uint64_t total=0;
        for(;;) {
            auto n=stream.pull(scratch);
            if(!n) return 1;
            total+=*n;
            if(!*n) break;
        }
        if(total!=d.frames()) return 1;
    }
    for(auto &m:p.movies) {
        struct film { norma::bytes stream; unsigned expected; };
        auto status=video::decoder{}.run(film{m.video.slice(p.video),m.expected},
                                         [](unsigned,norma::bytes){return video::signal::next;});
        if(status!=video::signal::next) return 1;
    }
    std::println("{} tracks   {} movies",p.tracks.size(),p.movies.size());
    return 0;
}
// Reference pass uses serial decoding and ordinary reads. The pack under test
// comes from Koyuki's gathered reads and parallel stage and texture jobs.
int parity() {
    pack::mounted_pack mounted;
    if(!mounted.mount("mojo.aod")) return 1;
    auto jobs=hoshino::executor::open();
    auto src=assets::DiscAssetSource::open_game(norma::path(MOJO_ROOT)/"rom"/"Mojo! (USA).cue");
    if(!src || !jobs) return 1;
    sim::board title;
    auto b=sim::board::open(*src,&title);
    if(!b) return 1;
    auto data=cook::convert(*src,*b,std::move(title),**jobs);
    if(!data || !std::ranges::equal(cook::encode(*data),mounted.file.bytes())) return 1;
    auto &board=std::as_const(mounted.content.board);
    auto a=sim::start(*b),c=sim::start(board);
    for(unsigned i=0;i<10000;++i) {
        sim::TickEvents e{},f{};
        sim::step(a,*b,{},e);
        sim::step(c,board,{},f);
        if(e!=f || std::memcmp(&a,&c,sizeof a)) return 1;
    }
    auto hash=hoshino::state_hash128(std::as_bytes(std::span(&c,1)));
    std::println("Serial pack identical   10000 ticks {:016x}{:016x}",hash.hi,hash.lo);
    return 0;
}
}
