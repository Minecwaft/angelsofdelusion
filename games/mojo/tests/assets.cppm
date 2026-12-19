export module mojo_tests.assets;
import std;
import norma;
import mojo.assets;
import mojo.png;
import mojo.exporter;
import madi;

export namespace mojo_tests::assets {
using namespace norma;
using namespace mojo::assets;
using blob = std::vector<std::byte>;
void put(blob &b, unsigned pos, unsigned value) { std::memcpy(b.data() + pos, &value, 4); }

[[=madi::Suite{"assets", "bounded stage map and generation leases"}]] void stages() {
    std::set<unsigned> ids;
    unsigned references = 0;
    for (unsigned w = 0; w < 12; ++w)
        for (unsigned s = 1; s <= 19; ++s)
            if (auto id = stage_id(w, s)) {
                ++references;
                ids.insert(id);
            }
    madi::EXPECT!(references==128 && ids.size()==128 && stage_id(1,1)==102 && stage_id(11,18)==619);
    for(unsigned n=2;n<=19;++n)
        madi::EXPECT!(!stage_id(0,n)&&setup_group(0,n)==52);
    madi::EXPECT!(!stage_id(0,0)&&!stage_id(12,1)&&!stage_id(1,13)&&!stage_id(11,19));
    StageArena arena(68);
    blob raw(4);
    mojo::rez::record r{0, 4, 4, 43, 0, 0, 0};
    madi::REQUIRE!(arena.add({1},r,raw));
    auto handle = arena.find({1});
    madi::REQUIRE!(handle);
    auto view = arena.view(*handle);
    madi::REQUIRE!(view);
    madi::EXPECT!(std::uintptr_t(view->data())%64==0);
    madi::EXPECT!(!arena.add({1},r,raw));
    r.flags = 1;
    madi::EXPECT!(!arena.add({2},r,raw));
    r.flags = 0;
    madi::REQUIRE!(arena.add({2},r,raw));
    madi::EXPECT!(!arena.add({3},r,raw)&&arena.view(*handle)->data()==view->data());
    arena = StageArena(1);
    madi::EXPECT!(!arena.view(*handle));
}
[[=madi::Suite{"assets", "exact grid layers padded planes and opaque tail"}]] void grid() {
    blob b(300 + 36 + 20 + 216);
    put(b, 92, 1);
    put(b, 96, 1);
    put(b, 324, 3);
    put(b, 328, 1);
    put(b, 332, 4);
    b[354] = std::byte{23};
    auto g = Grid::parse(b);
    madi::REQUIRE!(g&&g->layers.size()==1&&g->tail.size()==216);
    auto &l = g->layers.front();
    madi::EXPECT!(l.cell(4,2,0)==23&&!l.cell(5,0,0)&&!l.cell(1,3,0));
    for (unsigned n = 0; n < b.size(); ++n)
        madi::EXPECT!(!Grid::parse(bytes(b).first(n)));
    put(b, 324, ~0u);
    madi::EXPECT!(!Grid::parse(b));
}
[[=madi::Suite{"assets", "object records preserve order and ignore serialized pointers"}]] void objects() {
    blob b(300 + 44 + 36);
    put(b, 288, 1);
    put(b, 296, ~0u);
    put(b, 300, 'A');
    put(b, 332, 1);
    put(b, 336, 42);
    put(b, 344, std::bit_cast<unsigned>(2.f));
    auto o = Objects::parse(b);
    madi::REQUIRE!(o&&o->sets.size()==1);
    auto &set = o->sets[0];
    madi::EXPECT!(set.kind==42&&set.name=="A"&&set.transform(0)->front()==2.f&&!set.transform(1));
    for (unsigned n = 0; n < b.size(); ++n)
        madi::EXPECT!(!Objects::parse(bytes(b).first(n)));
    put(b, 332, ~0u);
    madi::EXPECT!(!Objects::parse(b));
}
[[=madi::Suite{"assets", "RGBA RGB5A1 and indexed CLUT including lossless PNG"}]] void textures() {
    blob b(68), out(4);
    put(b, 0, 65537);
    put(b, 4, 4);
    put(b, 64, 0x80123456);
    auto t = Texture::parse(b);
    madi::REQUIRE!(t&&t->rgba8(out,false));
    madi::EXPECT!(out[3]==std::byte{128});
    madi::REQUIRE!(t->rgba8(out));
    madi::EXPECT!(out[3]==std::byte{255}&&out[0]==std::byte{0x56});
    auto png = mojo::png::encode(1, 1, out);
    madi::EXPECT!(png&&png->size()>8&&!mojo::png::encode(0,1,out));
    put(b, 4, 2 | (2 << 16));
    put(b, 64, 0x801f);
    t = Texture::parse(b);
    madi::REQUIRE!(t&&t->rgba8(out));
    madi::EXPECT!(out[0]==std::byte{255}&&out[1]==std::byte{}&&out[3]==out[0]);
    put(b, 4, 1 | (19 << 16));
    put(b, 16, 129);
    put(b, 64, 8);
    blob palette(1040);
    put(palette, 0, 256);
    put(palette, 12, 4);
    put(palette, 16 + 16 * 4, 0x201234ab);
    madi::EXPECT!(!Texture::parse(b));
    t = Texture::parse(b, palette);
    madi::REQUIRE!(t&&t->rgba8(out));
    madi::EXPECT!(out[0]==std::byte{0xab}&&out[3]==std::byte{64}&&!t->rgba8(buffer(out).first(3)));
    for (unsigned n = 0; n < palette.size(); ++n)
        madi::EXPECT!(!Texture::parse(b,bytes(palette).first(n)));
    for (unsigned width : {16u,32u}) {
        blob pixels(width*8), colors(1024), rgba(width*8*4);
        for (unsigned x=0;x<width*8;++x) {
            pixels[x]=std::byte(x);
            unsigned i=(x&~24u)|((x&8)<<1)|((x&16)>>1);
            colors[i*4]=std::byte(x);
        }
        Texture strip{width,8,width,19,129,pixels,colors};
        madi::REQUIRE!(strip.rgba8(rgba));
        madi::EXPECT!(rgba[4]==std::byte{4} && rgba[width*8]==std::byte{17});
        std::array<bool,256> seen{};
        for (unsigned x=0;x<width*8;++x) {
            auto value=std::to_integer<unsigned>(rgba[x*4]);
            madi::REQUIRE!(value<width*8 && !seen[value]);
            seen[value]=true;
        }
    }
    // TEX0 can describe an 8x8 image in a 16x8 transfer.
    blob padded(64+128), visible(8*8*4);
    put(padded,0,16|(8<<16));
    put(padded,4,16|(19<<16));
    put(padded,16,129);
    put(padded,28,0x0303);
    for (unsigned i=64;i<padded.size();i+=4) put(padded,i,0x0808);
    auto small = Texture::parse(padded,palette);
    madi::REQUIRE!(small && small->width==8 && small->height==8 && small->rgba8(visible));
    for (unsigned i=0;i<visible.size();i+=4) madi::REQUIRE!(visible[i]==std::byte{0xab});
    // A lone zero TW or TH (one texel on the GS) is a corrupt header. Both zero keep the header size.
    put(padded,28,0x0003);
    madi::EXPECT!(!Texture::parse(padded,palette));
    put(padded,28,0x0300);
    madi::EXPECT!(!Texture::parse(padded,palette));
    put(padded,28,0x0000);
    small = Texture::parse(padded,palette);
    madi::EXPECT!(small && small->width==16 && small->height==8);
    put(padded,28,0x0305);
    madi::EXPECT!(!Texture::parse(padded,palette));
    put(b, 4, 1 | (20 << 16));
    madi::EXPECT!(!Texture::parse(b,palette));
}
[[=madi::Suite{"assets", "exports require explicit scope and representation"}]] void exports() {
    std::vector<std::string> args{"dump", "image", "--resource", "1", "--output", "file"};
    madi::EXPECT!(!mojo::tools::parse(args));
    args.push_back("--stored");
    madi::EXPECT!(mojo::tools::parse(args).has_value());
    args.push_back("--decoded");
    madi::EXPECT!(!mojo::tools::parse(args));
}
}
