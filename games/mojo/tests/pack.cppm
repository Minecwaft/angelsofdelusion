export module mojo_tests.pack;
import std;
import hoshino;
import aria;
import madi;
import madi.bench;
import mojo.pack;
import mojo.cook;
import mojo.assets;
import mojo.scene;
import mojo.stage;
import mojo.step;
import mojo.audio;
import mojo.audio_assets;

export namespace mojo_tests::pack_tests {
using namespace mojo;
using namespace mojo::pack;

[[=madi::Suite{"pack","RGBA reduction and alpha flags match scalar paths including one-axis tails"}]]
void pixels() {
    std::array<std::byte,131*9*4> data;
    std::array<std::byte,131*9*4> actual{},expected{};
    for(unsigned i=0;i<data.size();++i) data[i]=std::byte((i*53u+i/7)%256);
    for(unsigned h=1;h<=9;++h)
        for(unsigned w=1;w<=131;++w) {
            aria::reduce_unorm_reference(data.data(),expected.data(),w,h);
            aria::reduce_unorm(data.data(),actual.data(),w,h);
            madi::REQUIRE!(actual==expected);
        }
    for(unsigned alpha:{0u,1u,2u,3u,127u,255u}) {
        data.fill(std::byte{255});
        for(unsigned i=0;i<64;++i) {
            data[4*i+3]=std::byte(alpha);
            auto pixels=std::span(data).first((i+1)*4);
            madi::REQUIRE!(render::classify(pixels)==render::classify<false>(pixels));
            data[4*i+3]=std::byte{255};
        }
    }
}
// Small structurally complete image, independent of original media or a display.
std::vector<std::byte> fixture() {
    sim::board b;
    b.stages.resize(campaign::boards);
    b.wall.faces.resize(1);
    b.block.faces.resize(1);
    render::scene scene;
    scene.demo.stages.resize(1);
    scene.demo.recording.resize(sim::title_checkpoint+1);
    for(unsigned i=0;i<=campaign::boards;++i) {
        auto &level=i==campaign::boards?scene.demo.stages[0]:b.stages[i];
        level.group=i==campaign::boards?assets::stage_id(0,1):assets::stage_id(campaign::world(i),campaign::number(i));
        if(i<campaign::boards && campaign::golf(i)) level.extra[1].contacts=b.block;
        level.wall_contacts=b.wall;
        level.ground_contacts=b.block;
    }
    b.stages[0].help="Test";
    scene.help_lines[0][0]="Test";
    scene.hud_key_icon.resize(16);
    for(auto &strip:scene.animations) strip.resize(1);
    for(auto &strip:scene.bonus_icons) strip.resize(16);
    scene.status_icons[0].tiles.push_back({0,1});
    CookedAssets data;
    cook::writer w{data};
    if(!transfer(w,b) || !transfer(w,scene)) return {};
    data.ui.resize(1);
    data.vertices.resize(1);
    data.indices.resize(3);
    data.textures.push_back({{0,4},1,1,1,0,0,0,0});
    data.pixels.resize(4);
    data.sounds.resize(audio::effects::count,clip{{0,1},1,1});
    data.samples.resize(1);
    data.music.resize(2112);
    for(auto id:sound::music) data.tracks.push_back({{0,2112},id,17,4096,2,32,2048});
    data.video.resize(1);
    data.dialogue.resize(2);
    data.movies={{{0,1},{0,2},44100,348},{{0,1},{0,2},48000,270}};
    return cook::encode(data);
}
[[=madi::Suite{"pack","reflected static tables bind without allocations"}]]
void bind_views() {
    auto image=fixture();
    assets_view out;
    bool ok=false;
    auto counts=madi::bench::count([&]{ok=inspect(image,out).has_value();});
    madi::REQUIRE!(ok && counts && counts->allocations_tracked);
    madi::EXPECT!(!counts->allocations && !counts->frees);
    auto &b=std::as_const(out.board);
    madi::EXPECT!(b.stages.size()==campaign::boards && std::string_view(b.stages[0].help)=="Test");
    madi::EXPECT!(b.stages[0].wall_contacts.faces.data()==out.data.faces.data());
    madi::EXPECT!(out.scene.help_lines[0][0]=="Test");
}
[[=madi::Suite{"pack","corruption and resealed incompatible headers and ranges are rejected"}]]
void damaged() {
    auto image=fixture();
    assets_view out;
    madi::REQUIRE!(inspect(image,out));
    madi::EXPECT!(!inspect(bytes(image).first(image.size()-1),out));
    image[header_offset]^=std::byte{1};
    madi::EXPECT!(!inspect(image,out));
    image[header_offset]^=std::byte{1};
    header original;
    std::memcpy(&original,image.data()+header_offset,sizeof original);
    auto rejected=[&](auto mutate) {
        auto h=original;
        mutate(h);
        std::memcpy(image.data()+header_offset,&h,sizeof h);
        envelope::seal(image);
        return !inspect(image,out);
    };
    madi::EXPECT!(rejected([](header &h){++h.engine_schema;}));
    madi::EXPECT!(rejected([](header &h){++h.elf.lo;}));
    madi::EXPECT!(rejected([](header &h){++h.toc[0].offset;}));
    madi::EXPECT!(rejected([](header &h){h.toc[1].offset=h.toc[0].offset;}));
    madi::EXPECT!(rejected([](header &h){h.toc[0].bytes=~u64{};}));
    madi::EXPECT!(rejected([](header &h){++h.toc[1].count;}));
    std::memcpy(image.data()+header_offset,&original,sizeof original);
    auto t=out.data.textures.front();
    t.pixels.count=~0u;
    auto at=reinterpret_cast<const std::byte *>(out.data.textures.data())-image.data();
    std::memcpy(image.data()+at,&t,sizeof t);
    envelope::seal(image);
    madi::EXPECT!(!inspect(image,out));
}
}
