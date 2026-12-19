export module mojo.pack;
import std;
import hoshino;
import norma;
import aria;
import miyu;
import mojo.step;
import mojo.stage;
import mojo.assets;
import mojo.scene;
import mojo.effects;
import mojo.audio;
import mojo.audio_assets;

export namespace mojo::pack {
using u64=std::uint64_t;
using bytes=std::span<const std::byte>;
using envelope=hoshino::envelope<0x31444f41u,1>;
struct pack_record {
    consteval void on_complete(std::meta::info cls) const {
        hoshino::require_wire(cls,{.require_marker=false},"[[=pack_record]]");
    }
};
struct [[=pack_record{}]] [[gnu::explicit_padding]] range {
    unsigned first{},count{};
    bool fits(std::size_t size) const noexcept { return first<=size && count<=size-first; }
    auto slice(auto pool) const noexcept { return pool.subspan(first,count); }
};
struct [[=pack_record{}]] [[gnu::explicit_padding]] texture {
    range pixels;
    unsigned width,height,mips,world,cutout,opaque,clear;
};
struct [[=pack_record{}]] [[gnu::explicit_padding]] clip {
    range pcm;
    unsigned channels,step;
};
struct [[=pack_record{}]] [[gnu::explicit_padding]] track {
    range resource;
    unsigned id,flags,pitch,channels,channel_bytes,start;
};
struct [[=pack_record{}]] [[gnu::explicit_padding]] movie {
    range video,pcm;
    unsigned rate,expected;
};
struct [[=pack_record{}]] [[gnu::explicit_padding]] atlas {
    miyu::typeface regular,heading;
    float white_u,white_v;
    unsigned index;
    void restore(miyu::draw_list &draw) const noexcept {
        draw.regular=regular;
        draw.heading=heading;
        draw.white_u=white_u;
        draw.white_v=white_v;
    }
};
template<class T> using view=std::span<const T>;
template<class T> using buffer=std::vector<T>;
struct pack_blob {};
// One member list for the cooker buffers, mapped spans, schema and TOC.
template<template<class> class Store> struct manifest {
    [[=pack_blob{}]] Store<std::byte> metadata;
    [[=pack_blob{}]] Store<stage::vertex> vertices;
    [[=pack_blob{}]] Store<unsigned> indices;
    [[=pack_blob{}]] Store<render::part> parts;
    [[=pack_blob{}]] Store<texture> textures;
    [[=pack_blob{}]] Store<std::byte> pixels;
    [[=pack_blob{}]] Store<atlas> ui;
    [[=pack_blob{}]] Store<stage::face> faces;
    [[=pack_blob{}]] Store<stage::element> elements;
    [[=pack_blob{}]] Store<stage::platform_path> platforms;
    [[=pack_blob{}]] Store<stage::rock_spawn> rocks;
    [[=pack_blob{}]] Store<std::uint8_t> actors;
    [[=pack_blob{}]] Store<effects::rotation> rotations;
    [[=pack_blob{}]] Store<sim::recorded_control> controls;
    [[=pack_blob{}]] Store<char> text;
    [[=pack_blob{}]] Store<unsigned> sprites;
    [[=pack_blob{}]] Store<render::power_strip::tile> tiles;
    [[=pack_blob{}]] Store<clip> sounds;
    [[=pack_blob{}]] Store<std::int16_t> samples;
    [[=pack_blob{}]] Store<track> tracks;
    [[=pack_blob{}]] Store<std::byte> music;
    [[=pack_blob{}]] Store<movie> movies;
    [[=pack_blob{}]] Store<std::byte> video;
    [[=pack_blob{}]] Store<std::int16_t> dialogue;
};
using PackView=manifest<view>;
using CookedAssets=manifest<buffer>;
inline constexpr auto sections=std::define_static_array(std::meta::members_with<pack_blob>(^^PackView));
struct [[=pack_record{}]] [[gnu::explicit_padding]] entry {
    u64 offset,count,bytes;
};
struct [[=pack_record{}]] [[gnu::explicit_padding]] header {
    u64 media_schema,engine_schema;
    hoshino::hash128 elf,rez;
    u64 blob_count;
    entry toc[sections.size()];
};
inline constexpr u64 media_revision=1;
inline constexpr u64 engine_revision=[] consteval {
    hoshino::fnv64 h;
    h.add(hoshino::type_fingerprint<header,render::object,stage::element_kind,stage::lighting,effects::font_metrics>);
    template for(constexpr auto f:sections) {
        using span=[:std::meta::type_of(f):];
        using T=typename span::value_type;
        static_assert(hoshino::wire_check(^^T,{.require_marker=false}).why.empty());
        h.add(std::meta::identifier_of(f));
        h.add(hoshino::type_fingerprint<T>);
        h.add(alignof(T));
    }
    for(auto t:{^^render::scene,^^render::power_strip,^^sim::board,^^stage::StageDefinition,
                ^^stage::StageDefinition::terrain,^^stage::StageLayout,^^stage::CollisionGeometry}) {
        for(auto f:std::meta::nonstatic_data_members_of(t,std::meta::access_context::unprivileged())) {
            h.add(std::meta::identifier_of(f));
            h.add(std::meta::display_string_of(std::meta::type_of(f)));
        }
    }
    for(auto trait:stage::element_traits) {
        template for(constexpr auto m:std::meta::nonstatic_data_members_of(^^stage::element_trait,std::meta::access_context::unprivileged())) {
            auto v=trait.[:m:];
            [&]<class V>(V x) {
                if constexpr(std::is_floating_point_v<V>) h.add(std::bit_cast<unsigned>(x));
                else h.add(static_cast<u64>(x));
            }(v);
        }
    }
    h.add(campaign::boards);
    h.add(render::slots::end);
    for(auto id:sound::music) h.add(id);
    return h.h;
}();
constexpr u64 align_blob(u64 offset) noexcept { return (offset+63)&~u64{63}; }
inline constexpr u64 header_offset=64;

// Only fixed view descriptors live here. All variable-length assets stay mapped.
// The stage spans refer to this storage, so this object must remain stationary.
struct assets_view {
    std::array<stage::StageDefinition,campaign::boards+1> levels{};
    sim::board board{{}};
    render::scene scene;
    PackView data{};
    assets_view()=default;
    assets_view(const assets_view &)=delete;
    sound::descriptor music(unsigned world) const noexcept {
        auto &t=data.tracks[world];
        return {norma::source(t.resource.slice(data.music)),t.id,t.flags,t.pitch,t.channels,t.channel_bytes,t.start};
    }
};

// The same reflected walk emits and consumes compact scalar fields and typed
// ranges. Never write an STL owner, pointer, optional or implicit padding.
template<class T> auto &pool(auto &p) noexcept {
    if constexpr(std::same_as<T,stage::face>) return p.faces;
    else if constexpr(std::same_as<T,stage::element>) return p.elements;
    else if constexpr(std::same_as<T,stage::platform_path>) return p.platforms;
    else if constexpr(std::same_as<T,stage::rock_spawn>) return p.rocks;
    else if constexpr(std::same_as<T,std::uint8_t>) return p.actors;
    else if constexpr(std::same_as<T,sim::recorded_control>) return p.controls;
    else if constexpr(std::same_as<T,effects::rotation>) return p.rotations;
    else if constexpr(std::same_as<T,render::part>) return p.parts;
    else if constexpr(std::same_as<T,render::power_strip::tile>) return p.tiles;
    else if constexpr(std::same_as<T,unsigned>) return p.sprites;
    else static_assert(false,"Missing AOD table");
}
template<class Archive,class T> bool transfer(Archive &a,T &value) noexcept {
    using namespace std::meta;
    if constexpr(std::same_as<T,stage::StageGeometry> || std::same_as<T,render::scene::staging>) {
        // Geometry was merged by scene::load. GPU upload uses the flat sections.
        return true;
    } else if constexpr(std::same_as<T,stage::table<stage::StageDefinition>>) {
        for(auto &level:a.levels(value))
            if(!transfer(a,level)) return false;
    } else if constexpr(requires { value.view(); value.owned(); }) {
        return a.table(value,pool<typename T::value_type>(a.data));
    } else if constexpr(std::same_as<T,stage::help_text> || std::same_as<T,std::string_view>) {
        return a.text(value);
    } else if constexpr(std::same_as<T,bool>) {
        std::uint8_t flag=value;
        if(!a.scalar(flag) || flag>1) return false;
        value=flag!=0;
    } else if constexpr(std::same_as<T,std::inplace_vector<unsigned,2>>) {
        unsigned n=value.size();
        if(!a.scalar(n) || (n && n!=2)) return false;
        if constexpr(Archive::reading) {
            value.clear();
            for(unsigned i=0;i<n;++i) value.try_push_back(0u);
        }
        for(auto &id:value) if(!a.scalar(id)) return false;
    } else if constexpr(std::is_arithmetic_v<T> || std::same_as<T,effects::font_metrics> ||
                        std::same_as<T,stage::lighting> || std::same_as<T,stage::point>) {
        static_assert(!hoshino::wire_check(^^T,{.require_marker=false}));
        return a.scalar(value);
    } else if constexpr(std::ranges::range<T>) {
        for(auto &item:value) if(!transfer(a,item)) return false;
    } else {
        static_assert(std::is_class_v<T>);
        template for(constexpr auto f:nonstatic_data_members_of(^^T,access_context::unprivileged()))
            if(!transfer(a,value.[:f:])) return false;
    }
    return true;
}
struct reader {
    static constexpr bool reading=true;
    PackView &data;
    std::span<stage::StageDefinition> stages;
    bytes cursor;
    bool title{};
    auto levels(stage::table<stage::StageDefinition> &dest) noexcept {
        auto result=title?stages.last(1):stages.first(campaign::boards);
        dest.bind(result);
        title=true;
        return result;
    }
    bool scalar(auto &v) noexcept {
        if(cursor.size()<sizeof(v)) return false;
        std::memcpy(&v,cursor.data(),sizeof(v));
        cursor=cursor.subspan(sizeof(v));
        return true;
    }
    bool table(auto &dest,auto source) noexcept {
        range r;
        if(!scalar(r) || !r.fits(source.size())) return false;
        dest.bind(r.slice(source));
        return true;
    }
    template<class T> bool text(T &dest) noexcept {
        range r;
        if(!scalar(r) || !r.fits(data.text.size()) || r.count>255) return false;
        std::string_view s(r.slice(data.text));
        if constexpr(std::same_as<T,stage::help_text>) dest.bind(s);
        else dest=s;
        return true;
    }
};
[[=hoshino::hot]] inline bool bind_pack(bytes file,assets_view &out) noexcept {
    if(file.size()<header_offset+sizeof(header)+envelope::trailer) return false;
    auto payload_end=file.size()-envelope::trailer;
    header h;
    std::memcpy(&h,file.data()+header_offset,sizeof h);
    if(h.media_schema!=media_revision || h.engine_schema!=engine_revision || h.blob_count!=sections.size() ||
       h.elf!=rez::reviewed_elf || h.rez!=rez::reviewed_rez) return false;
    auto next=align_blob(header_offset+sizeof h);
    unsigned index=0;
    template for(constexpr auto f:sections) {
        using span=[:std::meta::type_of(f):];
        using T=typename span::value_type;
        auto e=h.toc[index++];
        if(e.offset!=next || next>payload_end || e.bytes>payload_end-next ||
           e.bytes%sizeof(T) || e.count!=e.bytes/sizeof(T) ||
           reinterpret_cast<std::uintptr_t>(file.data()+next)%alignof(T)) return false;
        out.data.[:f:]=span{std::start_lifetime_as_array<const T>(file.data()+next,e.count),e.count};
        next=align_blob(next+e.bytes);
    }
    if(next!=payload_end) return false;
    reader a{out.data,out.levels,out.data.metadata};
    return transfer(a,out.board) && transfer(a,out.scene) && a.cursor.empty();
}

// All references must be safe to use before exposing a view to gameplay.
// This is a local file check only. Multiplayer never inspects the pack.
inline bool valid(const assets_view &mounted) noexcept {
    auto &p=mounted.data;
    auto &s=mounted.scene;
    if(p.ui.size()!=1 || p.ui[0].index>=p.textures.size() || p.vertices.empty() ||
       p.indices.empty() || p.sounds.size()!=audio::effects::count ||
       p.tracks.size()!=std::size(sound::music) || p.movies.size()!=2 ||
       s.demo.recording.size()<=sim::title_checkpoint || s.demo.recording.size()>10000 ||
       mounted.board.block.faces.empty() || mounted.board.wall.faces.empty()) return false;
    for(auto &t:p.textures) {
        if(t.world>1 || t.cutout>1 || t.opaque>1 || t.clear>1 || !t.width || !t.height ||
           t.width>16384 || t.height>16384 || !t.pixels.fits(p.pixels.size()) ||
           t.mips!=(t.world?std::bit_width(std::max(t.width,t.height)):1u) ||
           t.pixels.count!=aria::rgba8_mips(t.width,t.height,t.mips).bytes) return false;
    }
    for(auto i:p.indices) if(i>=p.vertices.size()) return false;
    for(auto &part:p.parts)
        if(part.texture>=p.textures.size() || part.winding>2 || part.count%3 ||
           !range{part.first,part.count}.fits(p.indices.size())) return false;
    for(auto i:p.sprites) if(i>=p.textures.size()) return false;
    for(auto &t:p.tiles) if(t.texture>=p.textures.size()) return false;
    for(auto &strip:s.animations) if(strip.empty()) return false;
    for(auto &strip:s.bonus_icons) if(strip.size()!=16) return false;
    if(s.hud_key_icon.size()!=16 || s.status_icons[0].tiles.empty()) return false;
    template for(constexpr auto f:std::meta::nonstatic_data_members_of(^^render::scene,std::meta::access_context::unprivileged())) {
        using T=[:std::meta::type_of(f):];
        if constexpr(f==^^render::scene::max_stars || f==^^render::scene::title_stars || f==^^render::scene::help_leading) {
            // Counts and line spacing are the only unsigned non-texture fields.
        } else if constexpr(std::same_as<T,unsigned>) {
            if(s.[:f:]>=p.textures.size()) return false;
        } else if constexpr(std::is_array_v<T> && std::same_as<std::remove_extent_t<T>,unsigned>) {
            for(auto id:s.[:f:]) if(id>=p.textures.size()) return false;
        }
    }
    if(s.max_stars>sim::max_elements || s.title_stars>s.max_stars || s.help_leading>255) return false;
    for(unsigned i=0;i<s.help_lines.size();++i)
        for(auto line:s.help_lines[i]) if(!render::valid_help(line,i)) return false;
    for(unsigned i=0;i<mounted.levels.size();++i) {
        auto &def=mounted.levels[i];
        auto &l=def.layout;
        auto id=i==campaign::boards?assets::stage_id(0,1):assets::stage_id(campaign::world(i),campaign::number(i));
        if(def.group!=id || l.elements.size()>sim::max_elements || l.platforms.size()>3 ||
           def.wall_contacts.faces.empty() || def.ground_contacts.faces.empty()) return false;
        if(i<campaign::boards && s.element_rotations[i].size()!=l.elements.size()) return false;
        if(l.enemy_count>std::tuple_size_v<decltype(sim::World::enemies)> ||
           std::ranges::max(l.infuser_award_order)>=4 || (campaign::golf(i) && i<campaign::boards && !def.extra[1])) return false;
        for(auto &e:l.elements)
            if(e.kind>=stage::element_traits.size() || (stage::enemy_kind(e.kind) && e.enemy_index>=l.enemy_count))
                return false;
        for(auto index:l.actors) if(index>=l.elements.size()) return false;
        for(auto index:l.portals)
            if(index>=l.elements.size() || l.elements[index].kind_enum()!=stage::element_kind::transporter) return false;
        for(auto &path:l.platforms)
            if(!path.model || path.model>=def.extra.size() || !def.extra[path.model] ||
               path.count<2 || path.count>4) return false;
    }
    for(auto &c:p.sounds)
        if(!c.pcm.fits(p.samples.size()) || !c.pcm.count || !c.step || c.step>0x3fff*16 ||
           (c.channels!=1 && c.channels!=2) || c.pcm.count%c.channels) return false;
    for(unsigned i=0;i<p.tracks.size();++i) {
        auto &t=p.tracks[i];
        if(t.id!=sound::music[i] || t.flags!=17 || t.channels!=2 || !t.pitch || t.pitch>0x3fff ||
           !t.resource.fits(p.music.size()) || t.channel_bytes<32 || t.channel_bytes%16 ||
           t.start!=2048 || t.start+2ull*t.channel_bytes>t.resource.count) return false;
    }
    for(unsigned i=0;i<p.movies.size();++i) {
        auto &m=p.movies[i];
        if(!m.video.fits(p.video.size()) || !m.pcm.fits(p.dialogue.size()) || !m.video.count ||
           !m.pcm.count || m.pcm.count%2 || m.rate!=(i?48000u:44100u) || m.expected!=(i?270u:348u)) return false;
    }
    return true;
}
enum class problem { missing, unreadable, incompatible, corrupt };
inline hoshino::result<void,problem> inspect(bytes file,assets_view &out) noexcept {
    auto frame=envelope::open(file);
    if(!frame || frame->payload.data()!=file.data()+sizeof(hoshino::envelope_header) ||
       file.size()<header_offset+sizeof(header)+envelope::trailer)
        return std::unexpected(problem::corrupt);
    header h;
    std::memcpy(&h,file.data()+header_offset,sizeof h);
    if(h.media_schema!=media_revision || h.engine_schema!=engine_revision ||
       h.elf!=rez::reviewed_elf || h.rez!=rez::reviewed_rez) return std::unexpected(problem::incompatible);
    if(!bind_pack(file,out) || !valid(out)) return std::unexpected(problem::corrupt);
    return {};
}
struct mounted_pack {
    hoshino::win32::mapped_file file;
    assets_view content;
    static hoshino::result<hoshino::win32::mapped_file,problem> open(const norma::path &path) noexcept {
        auto map=hoshino::win32::map_read(path);
        if(!map) return std::unexpected(map.error()==std::errc::no_such_file_or_directory?
                                        problem::missing:problem::unreadable);
        if(map->size<header_offset+sizeof(header)+envelope::trailer) return std::unexpected(problem::corrupt);
        return std::move(*map);
    }
    hoshino::result<void,problem> mount(hoshino::win32::mapped_file map) noexcept {
        if(file.size) return std::unexpected(problem::unreadable);
        auto input=map.bytes();
        hoshino::win32::memory_range ranges[]{{const_cast<std::byte *>(input.data()),input.size()}};
        (void)hoshino::win32::prefetch(ranges);
        inspect(input,content)??;
        file=std::move(map);
        return {};
    }
    hoshino::result<void,problem> mount(const norma::path &path) noexcept {
        return mount(open(path)??);
    }
};
}
