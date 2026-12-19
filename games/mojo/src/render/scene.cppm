export module mojo.render:scene;
import std;
import sunna;
import doro;
import rio;
import rio.windows;
import hoshino;
import aria;
import mojo.stage;
import mojo.effects;
import mojo.draw_mode;
import miyu;
import mojo.coop;
import mojo.online;
import mojo.input;
import nangong;
import mojo.live;
import mojo.lobby;
import mojo.debug;
import mojo.video;
import mojo.save;
import mojo.assets;
import norma;
export import mojo.scene;


namespace mojo::render {
using namespace aria;
// The 640x448 logical canvas is displayed as 4:3 in the supplied 640x480 snapshots.
inline constexpr float viewport_aspect = 4.f / 3.f;
inline std::array<float, 2> viewport_scale(float aspect) noexcept {
    return {std::min(1.f, viewport_aspect / aspect), std::min(1.f, aspect / viewport_aspect)};
}
export struct presentation_layout {
    live::screen_size scene;
    std::array<float,2> hud,content,world;
    float gutter;
};
export inline presentation_layout layout_for(unsigned w,unsigned h,save::display_options display,
                                      save::antialias aa=save::antialias::off) noexcept pre(w && h) {
    float output=float(w)/h;
    float ratios[]{output,4.f/3,16.f/9,16.f/10,21.f/9};
    static_assert(std::size(ratios)==std::meta::enumerators_of(^^save::ratio).size());
    const unsigned index=unsigned(display.aspect);
    float aspect=index<std::size(ratios)?ratios[index]:output;
    auto hud=viewport_scale(aspect);
    std::array content{std::min(1.f,aspect/output),std::min(1.f,output/aspect)};
    float gutter=320.f*(1/hud[0]-1);
    hud[0]*=content[0];hud[1]*=content[1];
    live::screen_size scene{w,h};
    if(display.mode==save::window_mode::borderless && display.width && display.height) {
        // Older borderless settings may cap render resolution. Reduce both
        // dimensions together so the fullscreen resolve keeps the output ratio.
        float scale=std::min({1.f,float(display.width)/w,float(display.height)/h});
        scene={std::max(1u,unsigned(std::lround(w*scale))),
               std::max(1u,unsigned(std::lround(h*scale)))};
    }
    // A native output pixel covers exactly four subpixels. The linear
    // scene resolve samples their shared center, before HUD and glass.
    if(aa==save::antialias::ssaa) scene={2*w,2*h};
    // Preserve the PS2 projection scales. The HUD already corrects for aspect ratio.
    std::array world{effects::view_basis::horizontal*hud[0],
                     effects::view_basis::vertical*hud[1]};
    return {scene,hud,content,world,gutter};
}
inline constexpr auto vert = aria::spirv({
#embed "stage.vert.spv"
});
inline constexpr auto frag = aria::spirv({
#embed "stage.frag.spv"
});
inline constexpr auto frag_unmasked = aria::spirv({
#embed "stage_nomask.frag.spv"
});
inline constexpr auto frag_opaque = aria::spirv({
#embed "stage_opaque.frag.spv"
});
inline constexpr auto hud_vert = aria::spirv({
#embed "hud.vert.spv"
});
inline constexpr auto hud_frag = aria::spirv({
#embed "hud.frag.spv"
});
using constants = miyu::push_constants<draw_mode>;
static_assert(sizeof(constants) == 96 && sizeof(stage::vertex) == 32);
struct orb_rect { unsigned char color; float dx, dy, w, h, ay, au, av; };
inline constexpr orb_rect orbs[]{{3, 10, 38, 62, 60, 48, 71, 32},
                          {2, 12, 100, 58, 62, 110, 100, 0},
                          {0, 12, 164, 56, 57, 174, 100, 32},
                          {1, 13, 225, 62, 57, 232, 71, 0}};
using hoshino::two_digits;
using hoshino::label_text;
struct prepass_order {
    bool barrier{};
    float clear_radius = std::numeric_limits<float>::infinity();

    constexpr bool promote(bool covers, bool background, bool inside, float inner) noexcept {
        // Even opaque sky layers stay in pass two and constrain later foreground draws.
        bool early = covers && !background && !barrier && inside;
        if (background)
            clear_radius = std::min(clear_radius, inner * .99f);
        else if (!early)
            barrier = true;
        return early;
    }
};
static_assert([] {
    prepass_order order;
    if (order.promote(true, true, true, 100) || order.barrier || order.clear_radius != 99) return false;
    if (order.promote(false, true, false, 200) || order.clear_radius != 99) return false;
    if (!order.promote(true, false, true, 0)) return false;
    if (order.promote(true, false, false, 0)) return false;
    return order.barrier && !order.promote(true, false, true, 0);
}());
}
