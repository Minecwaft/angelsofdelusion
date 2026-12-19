export module miyu:glass;
import std;
import hoshino;
import aria;

export namespace miyu {
struct [[=hoshino::packed{32, 4}]] vertex {
    float x, y, alpha, r, g, b, u, v;
};
static_assert(sizeof(vertex) == 32);
struct command {
    unsigned x, y, width, height, first, count;
    int panel = -1;
    unsigned image=~0u; // a glass panel drawn before its window's widgets
};
// Downsample to 1/8, then reuse the 1/4 and 1/2 targets on the way back.
inline constexpr unsigned levels[]{0,1,2,1,0};
constexpr unsigned extent(unsigned pixels,unsigned level) {return std::max(1u,pixels>>(level+1));}
struct backdrop {
    aria::unique_image raw{}, blur[3]{};
    unsigned raw_slot{}, blur_slot[3]{}, width{}, height{};
    aria::unique_pipeline pipeline{};
};
// One glass window: its draw list, rect in pixels, corner radius and opacity.
struct panel {
    const void *list{};
    float x{}, y{}, width{}, height{}, radius{}, alpha{};
};
struct box { unsigned x0, y0, x1, y1; };
struct region { box copy; std::array<box,std::size(levels)> passes; };
using panel_list = std::inplace_vector<panel, 8>;
using blur_plan = std::inplace_vector<region, panel_list::capacity()>;
[[=hoshino::hot]] inline blur_plan blur_regions(const panel_list &panels, unsigned w, unsigned h) noexcept {
    blur_plan regions;
    if (!w || !h) return regions;
    unsigned hw = std::max(1u, w / 2), hh = std::max(1u, h / 2);
    // Work backwards from the final half-resolution scissor. Rounding the copy
    // outwards also covers the bilinear footprint on odd-sized swapchains.
    auto plan = [&](box v) {
        region result{};
        for(unsigned i=std::size(levels);i-->0;) {
            result.passes[i]=v;
            auto from=[&](unsigned pixels) { return i?extent(pixels,levels[i-1]):pixels; };
            // Cover the furthest tap plus the bilinear footprint in source texels.
            unsigned margin=i<3?2:4;
            auto lower=[&](unsigned x,unsigned n) {
                auto value=x*from(n)/extent(n,levels[i]);
                return value-std::min(value,margin);
            };
            auto upper=[&](unsigned x,unsigned n) {
                unsigned d=extent(n,levels[i]);
                return std::min(from(n),(x*from(n)+d-1)/d+margin);
            };
            v={lower(v.x0,w),lower(v.y0,h),upper(v.x1,w),upper(v.y1,h)};
        }
        result.copy=v;
        return result;
    };
    for (auto &g : panels) {
        auto edge = [](float v, unsigned bound) { return unsigned(std::clamp(v, 0.f, float(bound))); };
        box v{edge(std::floor((g.x - 4) * hw / w), hw), edge(std::floor((g.y - 4) * hh / h), hh),
              edge(std::ceil((g.x + g.width + 4) * hw / w), hw),
              edge(std::ceil((g.y + g.height + 4) * hh / h), hh)};
        if (v.x0 >= v.x1 || v.y0 >= v.y1) continue;
        for (unsigned i = 0; i < regions.size();) {
            auto a = plan(v).copy, b = regions[i].copy;
            if (a.x1 <= b.x0 || b.x1 <= a.x0 || a.y1 <= b.y0 || b.y1 <= a.y0) {
                ++i;
                continue;
            }
            auto other = regions[i].passes.back();
            v = {std::min(v.x0, other.x0), std::min(v.y0, other.y0),
                 std::max(v.x1, other.x1), std::max(v.y1, other.y1)};
            regions[i] = regions.back();
            regions.pop_back();
            i = 0;
        }
        regions.unchecked_push_back(plan(v));
    }
    return regions;
}
}
