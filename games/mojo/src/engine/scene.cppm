export module mojo.scene;
import std;
import hoshino;
import norma;
import aria;
import mojo.stage;
import mojo.assets;
import mojo.effects;
import mojo.step;

export namespace mojo::render {
using aria::front_face;
struct texture_info {
    unsigned w, h, slot{};
    bool world_material{};
    bool cutout{};
    bool opaque{}; // every alpha is 255: draws in the depth prepass and without blending
    bool clear{};  // some alpha is below 0.01: the shader may clear the sample mask
};
static_assert(sizeof(texture_info)==16);
struct image_data : texture_info {
    std::vector<std::byte> rgba;
};
struct coverage {
    bool zero{},graded{},low{};
    bool operator==(const coverage &) const=default;
};
// Only binary coverage maps get cutout filtering. Preserve graded alpha
// on reflective floors, ice and clouds. Alpha >= 3/255 stays above 0.01.
template<bool Vectorized=true> inline coverage classify(norma::bytes rgba) noexcept {
    coverage result;
    std::size_t i=0;
    if constexpr(Vectorized) {
        using bytes=std::simd::vec<unsigned char,64>;
        using pixels=std::simd::vec<unsigned,16>;
        for(;i+64<=rgba.size();i+=64) {
            auto block=std::simd::partial_load<bytes>(reinterpret_cast<const unsigned char *>(rgba.data()+i),64);
            auto alpha=std::bit_cast<pixels>(block)>>24;
            result.zero|=std::simd::any_of(alpha==0u);
            result.graded|=std::simd::any_of((alpha!=0u)&(alpha!=255u));
            result.low|=std::simd::any_of(alpha<3u);
        }
    }
    for(i+=3;i<rgba.size();i+=4) {
        auto alpha=std::to_integer<unsigned>(rgba[i]);
        result.zero|=alpha==0;
        result.graded|=alpha!=0 && alpha!=255;
        result.low|=alpha<3;
    }
    return result;
}
// Disc strips can be open, double-sided or use opposite winding. Only cull
// closed consistently oriented shells with a nonzero signed volume.
inline std::optional<front_face> shell(const stage::StageGeometry &mesh) {
    using xyz=std::array<float,3>;
    using edge=std::pair<xyz,xyz>;
    std::vector<edge> edges,reverse;
    auto position=[&](unsigned i) {
        auto p=mesh.vertices[mesh.indices[i]].position;
        return xyz{p.x,p.y,p.z};
    };
    double volume=0;
    for(unsigned i=0;i+2<mesh.indices.size();i+=3) {
        auto a=position(i),b=position(i+1),c=position(i+2);
        if(a==b || b==c || c==a) continue;
        volume+=a[0]*(b[1]*c[2]-b[2]*c[1])+a[1]*(b[2]*c[0]-b[0]*c[2])+a[2]*(b[0]*c[1]-b[1]*c[0]);
        for(auto [x,y]:{edge{a,b},edge{b,c},edge{c,a}}) {
            edges.emplace_back(x,y);
            reverse.emplace_back(y,x);
        }
    }
    if(!volume) return {};
    std::ranges::sort(edges);
    std::ranges::sort(reverse);
    if(edges!=reverse) return {};
    return volume>0?front_face::counter_clockwise:front_face::clockwise;
}
struct part {
    unsigned first, count, texture;
    unsigned winding{};
    std::optional<front_face> face() const noexcept {
        if(!winding) return {};
        return front_face(winding-1);
    }
};
enum object : unsigned {
    wall,
    ground,
    ball,
    red,
    solid,
    sky,
    stars,
    rock,
    green,
    blue,
    yellow,
    ice,
    title_sky,
    nebula,
    title_wall,
    title_floor,
    transport,
    ball_green,
    ball_blue,
    ball_yellow,
    star_base,
    container_yellow,
    key_model,
    lock_model,
    portal_model,
    total
};
constexpr object marble_model(unsigned color) noexcept {
    return match (color) -> object {
        case 0 => ball;
        case 1 => ball_green;
        case 2 => ball_blue;
        case 3 => ball_yellow;
        case _ => ball;
    };
}
namespace slots {
inline constexpr unsigned first_actor = 3021, last_actor = 3094, first_solid_actor = 3040;
inline constexpr unsigned stages = total, skies = stages + 2 * campaign::boards,
    actors = skies + 3 * campaign::golf_world, terrain = actors + last_actor - first_actor + 1,
    end = terrain + 4 * campaign::boards;
}
constexpr object stage_wall(unsigned stage) noexcept { return object(slots::stages + 2 * stage); }
constexpr object stage_ground(unsigned stage) noexcept { return object(slots::stages + 2 * stage + 1); }
// InitScreenBitmaps 263bd0, World 1 branch: helpGraphics entries for the {n} tokens of
// TextOutputDrawEmbedded. DrawScreenGraphic 25dfb0 draws at x + dx, y + dy and advances w + dx.
struct help_glyph {
    unsigned atlas;
    float u, v, w, h, dx, dy;
};
inline constexpr help_glyph help_icon[]{{3683, 92, 0, 29, 31, 7, -5},  {3683, 62, 0, 31, 31, 7, -5},
                                 {3683, 61, 31, 30, 30, 7, -5}, {3683, 92, 32, 30, 31, 7, -4},
                                 {3683, 32, 0, 30, 31, 7, -8},  {3683, 0, 0, 31, 31, 7, -8},
                                 {3683, 3, 32, 25, 32, 7, -5},  {3683, 30, 32, 27, 32, 7, -5},
                                 {3634, 4, 30, 26, 26, 7, -4},  {3634, 4, 2, 26, 26, 7, -4}};
constexpr object layer(unsigned w, unsigned i) { return object(slots::skies + (w-1)*3+i); }
constexpr object actor(unsigned group) pre(group >= slots::first_actor && group <= slots::last_actor) {
    return object(slots::actors + group - slots::first_actor);
}
constexpr object terrain(unsigned index,unsigned id) { return object(slots::terrain+4*index+id); }
inline constexpr help_glyph help_sprite(unsigned world, unsigned id) {
    constexpr help_glyph middle[]{
        {3684,1,1,33,29,7,-5},{3684,36,2,33,28,7,-5},{3684,71,2,33,28,7,-5},
        {3684,2,31,30,32,7,-5},{3684,33,30,31,33,7,-5},{3684,67,32,34,32,7,-5}};
    constexpr help_glyph late[]{
        {3685,1,1,29,29,7,-5},{3685,33,1,31,29,7,-5},{3685,65,1,30,30,7,-5},
        {3685,97,1,30,30,7,-5},{3685,1,30,30,30,7,-5},{3685,33,30,30,30,7,-5},
        {3685,65,31,29,29,7,-5},{3685,96,31,30,29,7,-5},{3685,1,60,28,27,7,-5},{3685,33,60,29,27,7,-5}};
    if (world>=5 && id>=15) return late[id-15];
    if (world>=5 && id>=1 && id<=6) return late[id+3];
    if (world>=2 && id>=9 && id<=14) return middle[id-9];
    if (world>=2 && id>=1 && id<=4) return {3634,float(id==1 ? 4 : id==2 ? 4 : id==3 ? 32 : 60),id==1?30.f:2.f,26,26,7,-4};
    return help_icon[id];
}
inline bool valid_help(std::string_view line,unsigned n) noexcept {
    for(auto icon=line.find('{');icon!=line.npos;icon=line.find('{',icon+1)) {
        unsigned id{};
        auto end=line.find('}',icon);
        auto token=std::from_chars(line.data()+icon+1,line.data()+line.size(),id);
        if(token.ec!=std::errc{} || end==line.npos || token.ptr!=line.data()+end ||
           id>(n<11?9u:n<44?14u:18u)) return false;
    }
    return !std::ranges::any_of(line,[](unsigned char c){return c<32 || c>126;});
}
struct power_strip {
    struct tile { unsigned texture, ms; };
    stage::table<tile> tiles;
};
struct scene {
    // Only the upload owns decoded pixels and combined meshes. Draws keep texture_info.
    struct staging {
        std::vector<stage::vertex> vertices;
        std::vector<unsigned> indices;
        std::vector<image_data> textures;
        std::flat_map<unsigned,unsigned> materials;
        std::optional<unsigned> debug_atlas;
    } pending;
    // Co-op deviation: original paired marble emblem and remote chevron,
    // generated once at native menu resolution alongside the disc sprites.
    unsigned emblem{};
    void make_emblem() {
        emblem=unsigned(pending.textures.size());
        auto &im=pending.textures.emplace_back(image_data{{64,48},{}});
        im.rgba.resize(64*48*4);
        for(int y=0;y<48;++y) for(int x=0;x<64;++x) {
            auto paint=[&](unsigned r,unsigned g,unsigned b) {
                auto p=im.rgba.data()+4*(y*64+x);
                p[0]=std::byte(r);p[1]=std::byte(g);p[2]=std::byte(b);p[3]=std::byte{255};
            };
            for(int i=0;i<2;++i) {
                int u=x-(i?43:19),v=y-(i?20:15),d=u*u+v*v;
                if(d>225) continue;
                if(d>169) paint(53,21,82);
                else if((u+5)*(u+5)+(v+6)*(v+6)<11) paint(255,255,255);
                else {
                    int shine=std::clamp(175-4*u-6*v-d/2,0,255);
                    if(i) paint(shine/3,shine,128+shine/2);
                    else paint(128+shine/2,shine/2,shine/3);
                }
            }
            int edge=y-37+std::abs(x-9);
            if(y>=37 && edge>=5 && edge<=10) {
                if(edge==5 || edge==10) paint(53,21,82);
                else paint(255,222,76);
            }
        }
    }
    hoshino::result<void> prepare_debug(auto &selector) {
        pending.debug_atlas=unsigned(pending.textures.size());
        auto &atlas=pending.textures.emplace_back();
        return selector.atlas(atlas.w,atlas.h,atlas.rgba);
    }
    stage::table<part> parts[slots::end];
    // The nearest and farthest vertex of each object from its model origin. Rotation about that
    // origin keeps both, so they bound the object wherever the renderer places it.
    float inner[slots::end], outer[slots::end]{};
    scene() { std::ranges::fill(inner, std::numeric_limits<float>::infinity()); }
    std::array<stage::table<effects::rotation>,campaign::boards> element_rotations;
    norma::result<void> add(object id, const stage::StageGeometry &m, const assets::StageArena &arena) {
        auto &[vertices,indices,textures,materials,_]=pending;
        auto base = unsigned(vertices.size()), first = unsigned(indices.size());
        vertices.insert(vertices.end(), m.vertices.begin(), m.vertices.end());
        for (auto &v : m.vertices) {
            float r = std::sqrt(v.position.x * v.position.x + v.position.y * v.position.y + v.position.z * v.position.z);
            inner[id] = std::min(inner[id], r);
            outer[id] = std::max(outer[id], r);
        }
        for (auto i : m.indices)
            indices.push_back(base + i);
        bool candidate=id==ball || (id>=ball_green && id<=ball_yellow) || id==rock ||
                       id==red || id==green || id==blue || id==yellow || id==solid ||
                       id==key_model || id==lock_model || id==container_yellow;
        auto winding=candidate?shell(m):std::optional<front_face>{};
        for (auto batch : m.batches) {
            auto [it,inserted]=materials.try_emplace(batch.material,unsigned(textures.size()));
            if (inserted) {
                auto index=atlas(arena,{batch.material>>16,batch.material&65535})??;
                auto &data=textures[index];
                data.world_material=true;
                auto [zero,graded,low]=classify(data.rgba);
                data.cutout = zero && !graded;
                data.opaque = !zero && !graded;
                data.clear = low;
            }
            parts[id].push_back({first + batch.first, batch.count, it->second,winding?1u+unsigned(*winding):0u});
        }
        return {};
    }
    unsigned dark{}, light{}, icons[campaign::golf_world]{}, meter[26]{}, logo{}, arrows{}, cursor{};
    unsigned frame_texture{}, corner{}, plaque[campaign::worlds]{}, stage_info[campaign::worlds]{}, small{}, small_dark{}, menu_light{}, menu_dark{},
        help_icons{}, buttons{};
    // helpStrings 28c400 indexed by the stage's helpStageNums position.
    std::array<std::array<std::string_view, 8>, sim::playable_stages> help_lines{};
    sim::board demo{{}};
    const stage::StageLayout &title() const { return demo.stages.front().layout; }
    unsigned sparks[5]{}, infuser_sparks[4]{}, turbo[12]{}, halo{}, skid{}, trail{};
    std::array<stage::table<unsigned>, 4> bonus_icons{};
    stage::table<unsigned> hud_key_icon{};
    effects::font_metrics letters{}, small_letters{}, menu_bright{}, menu_dim{};
    norma::result<unsigned> atlas(const assets::StageArena &arena, assets::ResourceId id) {
        auto t = assets::Texture::parse(arena.read(id)??)??;
        auto &im = pending.textures.emplace_back(image_data{{t.width,t.height},{}});
        im.rgba.resize(t.width * t.height * 4);
        t.rgba8(im.rgba, true)??;
        return unsigned(pending.textures.size() - 1);
    }
    std::array<stage::table<unsigned>,4> animations{};
    unsigned golf_faces[4]{};
    unsigned balls[4]{}, max_stars{}, title_stars{}, help_leading{}, middle_icons{}, late_icons{};
    std::array<power_strip,18> status_icons{};

    norma::result<void> load(assets::DiscAssetSource &src, const sim::board &b, sim::board &&title_board) {
        constexpr auto actor_ids = [] consteval {
            std::vector<unsigned> groups;
            // Ball skins, steel and golf have no corresponding grid element.
            for (unsigned id = slots::first_actor; id <= 3033; ++id) groups.push_back(id);
            for (auto &spec : stage::element_traits)
                for (unsigned id : {spec.model_group, spec.container_group}) {
                    if (!id) continue;
                    if ((id < slots::first_actor || id > 3033) && (id < slots::first_solid_actor || id > slots::last_actor))
                        throw "element group outside actor slots";
                    if (!std::ranges::contains(groups, id)) groups.push_back(id);
                }
            for (unsigned id = 3091; id <= 3094; ++id) groups.push_back(id);
            std::ranges::sort(groups);
            return std::define_static_array(groups);
        }();
        static constexpr std::pair<object,assets::ResourceId> models[]{
            {transport,{3067,1}}, {ball,{3017,1}}, {red,{3034,1}}, {solid,{3039,1}}, {rock,{3098,1}},
            {green,{3035,1}}, {blue,{3036,1}}, {yellow,{3037,1}}, {ice,{3038,1}}, {title_sky,{50,7}},
            {ball_green,{3018,1}}, {ball_blue,{3019,1}}, {ball_yellow,{3020,1}}, {star_base,{3066,1}},
            {container_yellow,{3048,1}}, {key_model,{3050,1}}, {lock_model,{3051,1}}, {portal_model,{3095,1}}};
        // Actor materials can reference the same groups as the common models.
        constexpr auto groups = [=] consteval {
            std::vector<unsigned> ids{3601,3602,3605,3606,3607,3608,3612,3604,3647,3648,3649,3650,
                3651,3652,3653,3654,3655,3656,3689,3690,3692,3609,3610,3683,3614,3628,3629,3632,3636,
                3634,3001,3002,3003,3004,3005,3014,3006,3007,3009,3010,3011,3012,3638,3639,3640,3641,
                3691,3684,3685,3693,3694,3695,3696,3697,3698,3699,3700,3701,3621,3622,3623,3624,3070,
                3072,3657,3658,3659,3660,3687,3688};
            for (auto [slot,id] : models) ids.push_back(id.group);
            ids.append_range(actor_ids);
            std::ranges::sort(ids);
            ids.erase(std::ranges::unique(ids).begin(),ids.end());
            return std::define_static_array(ids);
        }();
        auto arena = src.load(groups)??;
        auto mesh = [&](object slot,const assets::StageArena &from,assets::ResourceId id) -> norma::result<void> {
            return add(slot,stage::StageGeometry::parse(from.read(id)??)??,from);
        };
        constexpr unsigned strips[]{3070,3072,3687,3688};
        for (unsigned i=0; i<4; ++i) {
            golf_faces[i] = atlas(arena,{3657+i})??;
            for (auto &entry : arena.entries())
                if (entry.id.group == strips[i]) {
                    auto index=atlas(arena,entry.id)??;
                    pending.textures[index].world_material=i<2; // actor strips, then two HUD strips
                    animations[i].push_back(index);
                }
            if (animations[i].empty())
                return norma::fail(norma::error_code::not_found,norma::operation::lookup,strips[i]);
        }
        for (unsigned i=0;i<4;++i)
            balls[i] = atlas(arena,{3621+i})??;
        for (unsigned w = 1; w <= campaign::golf_world; ++w) {
            unsigned group = assets::worlds[w];
            unsigned ids[]{group, group+1, 3660+w, 3670+w};
            bool golf = w == campaign::golf_world;
            auto local = src.load(std::span(ids).first(golf ? 2 : 4))??;
            if (!golf) {
                plaque[w-1] = atlas(local, {3660+w})??;
                stage_info[w-1] = atlas(local, {3670+w})??;
            }
            // InitWorld uses the final world model and up to two optional environment layers.
            for (auto &entry : local.entries()) {
                if (entry.header.type != 28 || (entry.id.group != group && entry.id.group != group+1))
                    continue;
                unsigned index = entry.id.group == group ? 0 : entry.id.child+1;
                if (index > 2)
                    return norma::fail(norma::error_code::invalid_record, norma::operation::decode, group);
                mesh(layer(w,index),local,entry.id)??;
            }
            for (unsigned n = 1; n <= (golf ? campaign::holes : campaign::stages(w)); ++n) {
                auto i = campaign::board_index(w,n);
                auto &def = b.stages[i];
                unsigned count = 0;
                auto &rotations=element_rotations[i];
                rotations.reserve(def.layout.elements.size());
                for (auto &elem : def.layout.elements) {
                    count += sim::is_infuser_kind(elem.kind);
                    rotations.push_back(elem.rotation ? effects::axis_angle({0,0,1},-elem.rotation)
                                                      : effects::rotation{0,0,0,1});
                }
                max_stars = std::max(max_stars, count);
                add(stage_wall(i), def.walls, local)??;
                add(stage_ground(i), def.ground, local)??;
                for (unsigned j=0;j<def.extra.size();++j)
                    if (def.extra[j])
                        add(terrain(i,j),def.extra[j].mesh,local)??;
            }
        }
        for (unsigned group : actor_ids) {
            auto model_entry = std::ranges::find_if(arena.entries(), [group](auto &entry) {
                return entry.id.group == group && entry.header.type == 28;
            });
            if (model_entry == arena.entries().end())
                return norma::fail(norma::error_code::not_found, norma::operation::lookup, group);
            mesh(actor(group),arena,model_entry->id)??;
        }
        for (auto [slot,id] : models) mesh(slot,arena,id)??;
        for (unsigned i = 0; i < 5; ++i)
            sparks[i] = atlas(arena, {3001 + i})??;
        for (unsigned i = 0; i < 4; ++i)
            infuser_sparks[i] = atlas(arena, {3009 + i})??;
        skid = atlas(arena, {3014})??;  // DrawBrakeParticles 24cec0
        trail = atlas(arena, {3006})??; // DrawTurboParticles 24d2b0
        demo=std::move(title_board);
        auto &menuBoard=demo.stages.front();
        title_stars = 0;
        for (auto &elem : menuBoard.layout.elements)
            title_stars += sim::is_infuser_kind(elem.kind);
        max_stars = std::max(max_stars, title_stars);
        add(title_wall, menuBoard.walls, arena)??;
        add(title_floor, menuBoard.ground, arena)??;

        logo = atlas(arena, {3614})??;
        frame_texture = atlas(arena, {3629})??;
        if (pending.textures[frame_texture].w != 64 || pending.textures[frame_texture].h != 64)
            return norma::fail(norma::error_code::invalid_extent, norma::operation::decode);
        corner = atlas(arena, {3628})??;
        arrows = atlas(arena, {3632})??;
        if(pending.textures[arrows].w!=128 || pending.textures[arrows].h!=64)
            return norma::fail(norma::error_code::invalid_extent,norma::operation::decode);
        buttons = atlas(arena, {3634})??;
        cursor = atlas(arena, {3636})??;
        constexpr unsigned bonus_rsids[]{3639, 3641, 3640, 3638};
        for (unsigned c = 0; c < 4; ++c)
            for (unsigned f = 0; f < 16; ++f)
                bonus_icons[c].push_back(atlas(arena, {bonus_rsids[c], f})??);
        for (unsigned f = 0; f < 16; ++f)
            hud_key_icon.push_back(atlas(arena, {3691, f})??);
        dark = atlas(arena, {3602})??;
        light = atlas(arena, {3604})??;
        // InitWorldHUD 265140. Each art family has a different panel cut.
        constexpr unsigned hud[]{3647,3650,3653,3648,3651,3654,3649,3652,3655,3647,3656};
        for (unsigned w=0;w<std::size(hud);++w)
            icons[w] = w==9 ? icons[0] : atlas(arena,{hud[w]})??;
        for (unsigned i = 0; i < std::size(meter); ++i)
            meter[i] = atlas(arena, {3689, i})??;
        for (unsigned i = 0; i < 12; ++i)
            turbo[i] = atlas(arena, {3690, i})??;
        halo = atlas(arena, {3007})??;
        constexpr unsigned statuses[]{0,3,4,6,2,9,17,13,14,15};
        for (unsigned i=0;i<std::size(statuses);++i) {
            auto &tiles = status_icons[statuses[i]].tiles;
            for (auto &entry : arena.entries()) {
                if (entry.id.group != 3692+i) continue;
                auto bytes = arena.read(entry.id)??;
                if (bytes.size()<64 || entry.id.child!=tiles.size())
                    return norma::fail(norma::error_code::invalid_record,norma::operation::decode,entry.id.group);
                auto tex = atlas(arena,entry.id)??;
                tiles.push_back({tex,hoshino::load_le<std::uint16_t>(bytes,48)});
            }
            if (tiles.empty())
                return norma::fail(norma::error_code::not_found,norma::operation::lookup,3692+i);
        }
        middle_icons = atlas(arena,{3684})??;
        late_icons = atlas(arena,{3685})??;
        menu_dark = atlas(arena, {3606})??;
        menu_light = atlas(arena, {3608})??;
        small_dark = atlas(arena, {3612})??;
        if (!menu_dim.load(arena.read({3605})??, 27) ||
            !menu_bright.load(arena.read({3607})??, 27))
            return norma::fail(norma::error_code::invalid_header, norma::operation::decode);
        small = atlas(arena, {3610})??;
        help_icons = atlas(arena, {3683})??;
        auto metrics = arena.read({3609})??;
        // TextOutputDrawEmbedded 280e90 advances by glyph height plus the font gap.
        if (!small_letters.load(metrics, 22))
            return norma::fail(norma::error_code::invalid_header, norma::operation::decode);
        help_leading = 22 + hoshino::load_le<std::uint16_t>(metrics, 4);
        for (unsigned n = 0; n < b.stages.size(); ++n) {
            std::string_view lines=b.stages[n].help;
            if(lines.empty()) continue;
            for (auto &line : help_lines[n]) {
                auto nl = lines.find('\n');
                line = lines.substr(0, nl);
                lines = nl == std::string_view::npos ? std::string_view{} : lines.substr(nl + 1);
                while (!line.empty() && line.back() == ' ')
                    line.remove_suffix(1);
                if(!valid_help(line,n))
                    return norma::fail(norma::error_code::invalid_record,norma::operation::decode,n);
            }
        }
        auto table = arena.read({3601})??;
        if (!letters.load(table, 33))
            return norma::fail(norma::error_code::invalid_header, norma::operation::decode);
        return {};
    }
};
}
