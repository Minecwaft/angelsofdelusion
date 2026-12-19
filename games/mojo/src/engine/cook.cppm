export module mojo.cook;
import std;
import hoshino;
import norma;
import aria;
import miyu;
import mojo.scene;
import mojo.stage;
import mojo.step;
import mojo.assets;
import mojo.audio;
import mojo.audio_assets;
import mojo.video;
import mojo.pack;

namespace mojo::cook {
using namespace pack;
using norma::result,norma::fail,norma::operation,norma::error_code;

range append(auto &target,const auto &values) {
    range r{unsigned(target.size()),unsigned(values.size())};
    target.insert(target.end(),values.begin(),values.end());
    return r;
}
export struct writer {
    static constexpr bool reading=false;
    CookedAssets &data;
    auto &levels(auto &src) { return src; }
    bool scalar(const auto &v) {
        append(data.metadata,std::as_bytes(std::span(&v,1)));
        return true;
    }
    bool table(const auto &src,auto &dest) {
        return scalar(append(dest,src.view()));
    }
    bool text(std::string_view text) {
        return scalar(append(data.text,text));
    }
};
[[=hoshino::forbid{hoshino::effect_class::static_write,hoshino::effect_class::io}]]
void bake_chain(const render::image_data &image,const texture &t,std::span<std::byte> pixels) noexcept {
    std::memcpy(pixels.data(),image.rgba.data(),image.rgba.size());
    auto layout=aria::rgba8_mips(t.width,t.height,t.mips);
    for(unsigned j=1;j<t.mips;++j) {
        auto prev=layout.levels[j-1];
        aria::reduce_unorm(pixels.data()+prev.offset,pixels.data()+layout.levels[j].offset,prev.width,prev.height);
    }
}
result<void> bake_textures(CookedAssets &data,render::scene &scene,hoshino::executor &jobs) {
    auto &source=scene.pending.textures;
    u64 total=0;
    for(auto &t:source) {
        auto n=t.world_material?std::bit_width(std::max(t.w,t.h)):1u;
        auto layout=aria::rgba8_mips(t.w,t.h,n);
        if(!layout.bytes || layout.levels[0].bytes!=t.rgba.size() || total+layout.bytes>~0u)
            return fail(error_code::invalid_extent,operation::decode);
        data.textures.push_back({{unsigned(total),unsigned(layout.bytes)},t.w,t.h,n,
                                 t.world_material,t.cutout,t.opaque,t.clear});
        total+=layout.bytes;
    }
    data.pixels.resize(total);
    // The exclusive output intervals were fixed in material order above.
    jobs.parallel_for(unsigned(source.size()),[&](unsigned i) noexcept {
        const auto &t=data.textures[i];
        bake_chain(source[i],t,t.pixels.slice(std::span(data.pixels)));
    });
    return {};
}
result<void> media(CookedAssets &data,assets::DiscAssetSource &src) {
    audio::effects effects;
    effects.decode(src)??;
    for(auto &s:effects.sounds)
        data.sounds.push_back({append(data.samples,s.pcm()),s.channels,s.step});
    for(auto id:sound::music) {
        auto d=sound::open(src,id)??;
        if(!d.streamed() || d.channels!=2 || d.input.length()>~0u-data.music.size())
            return fail(error_code::invalid_extent,operation::decode);
        range r{unsigned(data.music.size()),unsigned(d.input.length())};
        data.music.resize(data.music.size()+r.count);
        d.input.read_exact(0,r.slice(std::span(data.music)))??;
        data.tracks.push_back({r,id,d.flags,d.pitch,d.channels,d.channel_bytes,d.start});
    }
    for(auto id:{3800u,3801u}) {
        auto m=video::open(src,id)??;
        data.movies.push_back({append(data.video,m.stream),append(data.dialogue,m.pcm),m.rate,m.expected});
    }
    return {};
}
export result<CookedAssets> convert(assets::DiscAssetSource &src,sim::board &board,sim::board &&title,hoshino::executor &jobs) {
    render::scene scene;
    scene.load(src,board,std::move(title))??;
    scene.make_emblem();
    miyu::draw_list debug;
    if(!scene.prepare_debug(debug)) return fail(error_code::io_failure,operation::decode);
    CookedAssets data;
    data.ui.push_back({debug.regular,debug.heading,debug.white_u,debug.white_v,*scene.pending.debug_atlas});
    writer w{data};
    if(!transfer(w,board) || !transfer(w,scene)) return fail(error_code::invalid_record,operation::write);
    data.vertices=std::move(scene.pending.vertices);
    data.indices=std::move(scene.pending.indices);
    bake_textures(data,scene,jobs)??;
    media(data,src)??;
    return data;
}
export std::vector<std::byte> encode(const CookedAssets &data) {
    header h{media_revision,engine_revision,rez::reviewed_elf,rez::reviewed_rez,sections.size(),{}};
    std::array<bytes,sections.size()> chunks{};
    unsigned i=0;
    auto offset=align_blob(header_offset+sizeof h);
    template for(constexpr auto f:std::meta::members_with<pack_blob>(^^CookedAssets)) {
        auto &items=data.[:f:];
        chunks[i]=std::as_bytes(std::span(items));
        h.toc[i]={offset,items.size(),chunks[i].size()};
        offset=align_blob(offset+chunks[i++].size());
    }
    // Check the exact image before the atomic rename. A failed conversion must
    // leave a user's previous pack intact even with --overwrite.
    std::vector<std::byte> image(offset+envelope::trailer);
    std::memcpy(image.data()+header_offset,&h,sizeof h);
    for(unsigned j=0;j<chunks.size();++j)
        if(!chunks[j].empty()) std::memcpy(image.data()+h.toc[j].offset,chunks[j].data(),chunks[j].size());
    envelope::seal(image);
    return image;
}
result<void> publish(const CookedAssets &data,const norma::path &output,bool replace) {
    auto image=encode(data);
    assets_view check;
    if(!inspect(image,check)) return fail(error_code::invalid_record,operation::write);
    auto suffix=std::format(L".{}.{}.tmp",hoshino::win32::process_id(),std::chrono::steady_clock::now().time_since_epoch().count());
    auto io=[](std::error_code ec) {
        return norma::failure{.code=ec==std::errc::file_exists?error_code::output_exists:error_code::io_failure,
                              .where=operation::write,.platform=ec};
    };
    return hoshino::win32::publish_stream(output,replace,suffix,[&](void *handle)->result<void> {
        hoshino::win32::write_all(handle,image)?? io;
        return {};
    },io);
}
}
export namespace mojo::cook {
norma::result<void> run(const norma::path &image,const norma::path &output,bool replace) {
    auto jobs=hoshino::executor::open({.workers=7});
    if(!jobs) return norma::fail(norma::error_code::io_failure,norma::operation::config);
    auto src=assets::DiscAssetSource::open_game(image,true)??;
    sim::board title;
    auto board=sim::board::open(src,&title,nullptr,jobs->get())??;
    auto data=convert(src,board,std::move(title),**jobs)??;
    publish(data,output,replace)??;
    pack::mounted_pack mounted;
    if(!mounted.mount(output)) return norma::fail(norma::error_code::invalid_record,norma::operation::read);
    return {};
}
}
