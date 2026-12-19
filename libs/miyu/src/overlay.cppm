export module miyu:overlay;
import std;
import aria;
import nangong;
import :glass;
import :draw;

namespace miyu {
using namespace aria;
inline constexpr auto glass_vert = aria::spirv({
#embed "overlay.vert.spv"
});
inline constexpr auto glass_frag = aria::spirv({
#embed "overlay.frag.spv"
});

inline constexpr auto widget_vert = aria::spirv({
#embed "widgets.vert.spv"
});
inline constexpr auto widget_frag = aria::spirv({
#embed "widgets.frag.spv"
});

export struct overlay_renderer {
    unique_pipeline widgets{};
    unique_image atlas{};
    unsigned atlas_slot{};
    overlay_constants parameters(unsigned sampler) const noexcept {
        return {0,atlas_slot,sampler};
    }
    static pipeline_desc widget_pipeline(format pixels) noexcept {
        return {widget_vert,widget_frag,pixels,{},true};
    }
    static pipeline_desc resolve_pipeline(format pixels) noexcept {
        return {glass_vert,glass_frag,pixels,{},false};
    }
    miyu::backdrop glass{};
    unique_image labels{};
    result<unsigned> prepare_labels(device &gpu,const auto &outputs) {
        std::inplace_vector<std::wstring_view,34> names;
        names.push_back(L"System Default");
        for(auto &entry:outputs) names.push_back(entry.label.data());
        names.push_back(L"Disconnected");
        constexpr unsigned width=560;
        unsigned height=48*unsigned(names.size());
        std::vector<std::byte> rgba(width*height*4);
        nangong::label_atlas(names,width,48,rgba).transform_error([](std::error_code e) {
            return fail(error::argument,e.value(),"Endpoint labels").error();
        })??;
        auto next=gpu.make(image_desc{width,height,format::rgba8_unorm,
            image_usage::sampled|image_usage::copy_dest})??;
        const auto slot=gpu.index(next)??;
        gpu.upload(next,rgba)??;
        labels=std::move(next);
        return slot;
    }
    result<const miyu::backdrop *> glass_backdrop(device &gpu, unsigned width, unsigned height, format pixels) {
        if (glass.raw)
            return &glass;
        auto target = [&](unsigned w, unsigned h, unsigned usage, unique_image &image, unsigned &slot) -> result<void> {
            image = gpu.make(image_desc{w, h, pixels, usage | image_usage::sampled,1,1,true})??;
            slot = gpu.index(image)??;
            return {};
        };
        glass = do -> result<miyu::backdrop> {
            miyu::backdrop next{};
            target(width, height, image_usage::copy_dest, next.raw, next.raw_slot)??;
            for (unsigned i = 0; i < std::size(next.blur); ++i)
                target(miyu::extent(width,i),miyu::extent(height,i), image_usage::color_target, next.blur[i],
                       next.blur_slot[i])??;
            const auto &v=glass_vert;
            const auto &p=glass_frag;
            next.pipeline = gpu.make(pipeline_desc{v, p, pixels, {}, true})??;
            next.width=width;
            next.height=height;
            do_return std::move(next);
        }??;
        return &glass;
    }
};
}
