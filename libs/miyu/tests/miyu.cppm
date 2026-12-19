export module miyu_tests;
import std;
import hoshino;
import miyu;
import nangong;
import madi;

export namespace miyu_tests {
using namespace miyu;
[[=madi::Suite{"glass", "Blur regions merge transitively and bound each pyramid level"}]]
void glass_bounds() {
    panel_list windows{{nullptr, 100, 100, 100, 70}};
    auto regions = blur_regions(windows, 1280, 720);
    madi::REQUIRE!(regions.size() == 1);
    auto [copy,passes]=regions.front();
    auto vertical=passes.back();
    madi::EXPECT!(copy.x0<96 && copy.x1>204 && copy.y0<96 && copy.y1>174);
    for(unsigned i=0;i<passes.size();++i) {
        auto r=passes[i];
        madi::EXPECT!(r.x0<r.x1 && r.y0<r.y1 && r.x1<=extent(1280,levels[i]) && r.y1<=extent(720,levels[i]));
    }
    madi::EXPECT!(vertical.x0 == 48 && vertical.x1 == 102 && vertical.y0 == 48 && vertical.y1 == 87);
    windows.push_back({nullptr, 450, 100, 100, 70});
    madi::EXPECT!(blur_regions(windows, 1280, 720).size() == 2);
    windows.push_back({nullptr, 280, 100, 100, 70});
    regions = blur_regions(windows, 1280, 720);
    madi::REQUIRE!(regions.size() == 1);
    madi::EXPECT!(regions[0].copy.x0==copy.x0 && regions[0].copy.x1>554);
    windows = {{nullptr, 1200, 680, 100, 70}};
    regions = blur_regions(windows, 1281, 721);
    madi::REQUIRE!(regions.size() == 1);
    madi::EXPECT!(regions[0].copy.x1 == 1281 && regions[0].copy.y1 == 721);
    madi::EXPECT!(regions[0].passes.back().x1 == 640 && regions[0].passes.back().y1 == 360);
    madi::EXPECT!(blur_regions(windows, 1, 1).empty());
}
enum class op { choose, next, slider, scrollbar };
using map = pointer_map<op, 640, 448, 4>;
[[=madi::Suite{"pointer", "Clicks fire on release, repeats replace the click, overflow drops regions"}]]
void clicks() {
    map m{};
    m.begin(1, 1280, 896, 1, 1);
    m.add(100, 100, 50, 50, op::choose, 3);
    m.add(300, 100, 50, 50, op::next, 1, true);
    for (unsigned i = 0; i < 4; ++i) m.add(0, 0, 1, 1);
    madi::EXPECT!(m.items.size() == 4);
    m.pointer(250, 250, 1, 0, 1000);
    madi::EXPECT!(!m.take(0, 1000));
    m.pointer(250, 250, 2, 10, 1000);
    auto click = m.take(10, 1000);
    madi::REQUIRE!(click.has_value());
    madi::EXPECT!(click->op == op::choose && click->row == 3 && m.points_to(op::choose, 3));
    m.pointer(650, 250, 1, 100, 1000);
    madi::EXPECT!(!m.take(400, 1000) && m.take(450, 1000) && m.take(530, 1000));
    m.pointer(650, 250, 2, 540, 1000);
    madi::EXPECT!(!m.take(540, 1000));
    m.begin(2, 1280, 896, 1, 1);
    madi::EXPECT!(m.items.empty() && !m.focused);
}
[[=madi::Suite{"pointer", "Slider drags report a clamped fraction until release"}]]
void drags() {
    map m{};
    m.begin(1, 640, 448, 1, 1);
    m.add(100, 50, 200, 40, op::slider, 1);
    m.pointer(150, 60, 1, 0, 1000);
    madi::EXPECT!(m.drag && m.fraction == .25f && m.changed == map::target{op::slider, 1});
    m.pointer(510, 90, 2, 1, 1000);
    madi::EXPECT!(!m.drag && m.fraction == 1);
}
struct options {
    unsigned mode{}, width{}, height{};
    bool operator==(const options &) const = default;
};
[[=madi::Suite{"display", "Keep countdown confirms, expires and reverts"}]]
void confirm() {
    nangong::display_confirm<options> flow{};
    flow.pending = {1, 1280, 720};
    flow.transition = nangong::display_change::presenting;
    madi::EXPECT!(!flow.presented(false) && flow.presented(true) && flow.transition == nangong::display_change::confirm);
    madi::EXPECT!(!flow.expired(14, true) && flow.expired(2, true));
    flow.revert({0, 0, 0});
    madi::EXPECT!(flow.transition == nangong::display_change::revert && flow.pending == options{});
    dropdown<op> list{op::choose, 9, 0};
    list.center(8);
    madi::EXPECT!(list.first == 4 && list.visible() == 5);
    list.scroll(0);
    madi::EXPECT!(list.first == 0 && list.cursor == 4 && !list.move(false) == false);
    nangong::display_catalog<options> catalog{};
    madi::EXPECT!(!catalog.supports(options{1, 640, 480}));
}
}
