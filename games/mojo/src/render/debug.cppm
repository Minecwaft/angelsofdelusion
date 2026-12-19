export module mojo.debug;
import std;
import aria;
import hoshino;
import mojo.step;
import mojo.save;
import mojo.input;
import nangong;

import miyu;
import shell;
import mojo.live;
export namespace mojo::debug {
using namespace miyu;
struct selection {
    unsigned bonus{}, stage{};
    unsigned balls{}, ball_skin{};
    bool jump{}, auto_win{};
};
class selector : public draw_list, public shell::fps_meter {
    pc::interface pointer;
    bool previous_down{},dragging{};
    float panel_x{},panel_y{},grab_x{},grab_y{};
    unsigned output_width{},output_height{};
    unsigned meter_width{},meter_height{};
    bool meter_cached{};
    bool active{}, auto_win_audio_pending{}, auto_win_had_colored_blocks{};
    unsigned page{1};
    float menu_fade{}, meter_fade{};
  public:
    // Co-op deviation: gameplay edits are offline only, including during lobby transitions.
    bool restricted{};
    static bool eligible(sim::phase flow) noexcept {
        using enum sim::phase;
        return flow == playing || flow == paused || flow == help || flow == infuser_select || flow == ball_select;
    }
    bool apply(selection choice, sim::World &w, const sim::board &board,
               const std::array<unsigned,3> &records) noexcept {
        if (restricted) return false;
        if (choice.jump || choice.bonus != w.result.bonus || choice.balls != w.mods.bonus ||
            choice.ball_skin != w.selected || choice.auto_win) {
            if (choice.jump) {
                sim::reset_world(w, board, choice.stage);
                w.result.records = records;
            }
            w.result.bonus = choice.bonus;
            w.mods.bonus = choice.balls;
            w.selected = choice.ball_skin;
            if (choice.auto_win && eligible(w.flow)) {
                auto &layout = sim::level(board, w).layout;
                auto_win_had_colored_blocks = w.goal.count[sim::red] || w.goal.count[sim::green] ||
                                              w.goal.count[sim::blue] || w.goal.count[sim::yellow];
                for (unsigned i = 0; i < layout.elements.size(); ++i)
                    if (sim::is_block_kind(layout.elements[i].kind)) {
                        w.broken.set(i);
                        w.breaking[i] = 0;
                    }
                w.goal.count = {};
                w.goal.final_blocks = true;
                w.goal.bonus_cleared = w.goal.is_bonus;
                w.velocity = {};
                w.speed = 0;
                w.grounded = 1;
                auto records = w.result.records;
                auto bonus = w.result.bonus;
                w.result = {};
                w.result.records = records;
                w.result.bonus = bonus;
                w.origin_z = w.position.z;
                w.flow = sim::phase::complete;
                auto_win_audio_pending = true;
            }
            if (w.flow == sim::phase::infuser_select)
                w.goal.bonus_cursor = sim::available_infusers(choice.bonus).empty() ? 4 : 0;
            return true;
        }
        return false;
    }
    void consume(sim::TickEvents &events) noexcept {
        if (std::exchange(auto_win_audio_pending, false)) {
            events.final_blocks = auto_win_had_colored_blocks;
            events.cleared = true;
        }
    }
  private:
    static float ease(float t) {
        t = std::clamp(t, 0.f, 1.f);
        return 1 - (1 - t) * (1 - t) * (1 - t);
    }
  public:
    selection update(bool &open, unsigned width, unsigned height, float dt, int x, int y, bool down,
                     unsigned stage, unsigned mask, unsigned balls, unsigned ball_skin, bool busy,
                     bool can_auto_win, const save::preferences &prefs, const aria::surface_status *surface = nullptr) {
        selection result{mask, stage, balls, ball_skin};
        if (restricted) {
            open = false;
            auto_win_audio_pending = auto_win_had_colored_blocks = false;
        }
        sample(dt, surface, prefs.vsync);
        // Only reuse a complete meter-only frame. Appending any native panel
        // invalidates reuse, even when it closed before the next update.
        bool alone=prefs.fps && !open && !active && meter_fade==1 && width && height;
        if(alone && meter_cached && cached() && width==meter_width && height==meter_height &&
           panels.empty() && commands.size()==1) return result;
        meter_cached=alone;meter_width=width;meter_height=height;
        auto &[vertices, indices] = *storage;
        vertices.clear();
        indices.clear();
        commands.clear();
        panels.clear();
        menu_fade = open ? std::min(1.f, menu_fade + dt / .18f) : 0;
        meter_fade = prefs.fps ? std::min(1.f, meter_fade + dt / .18f) : 0;
        if(prefs.fps) meter(*this,width,height,ease(meter_fade));
        if(!open || !width || !height) {
            active=dragging=false;pointer.cancel_press();previous_down=down;
            return result;
        }
        if(!active) page=campaign::world(stage);
        active=true;
        constexpr float w=392, h=504;
        float scale=std::min({width/(w+32),height/(h+32),std::max(1.f,height/1080.f)});
        if(output_width!=width || output_height!=height) {
            output_width=width;output_height=height;
            panel_x=(width-w*scale)/2;panel_y=(height-h*scale)/2;
            dragging=false;
        }
        auto pressed=down && !previous_down,released=!down && previous_down;
        previous_down=down;
        if(pressed && x>=panel_x && x<panel_x+(w-68)*scale && y>=panel_y && y<panel_y+62*scale) {
            dragging=true;grab_x=x-panel_x;grab_y=y-panel_y;
        }
        if(dragging) {
            panel_x=x-grab_x;panel_y=y-grab_y;
            dragging=down;
        }
        panel_x=std::clamp(panel_x,0.f,width-w*scale);
        panel_y=std::clamp(panel_y,0.f,height-h*scale);
        canvas paint{*this,float(width),float(height),std::round(panel_x),std::round(panel_y),scale};
        if(!miyu::draw_guard(*this,2)) return result;
        auto first=unsigned(indices.size()),base=unsigned(vertices.size());
        float alpha=ease(menu_fade);
        pointer.begin(page,width,height,1,1);
        paint.fill(0,0,w,h,26,0x101116,.77f);
        paint.label("Debug",28,36,25,canvas::white,.align=-1,.bold=true);
        auto control=[&](int id,float cx,float cy,float span,std::string_view label,
                         bool selected=false,bool enabled=true,unsigned color=canvas::amber) {
            float left=cx-span/2;
            if(enabled) paint.bind(pointer,left,cy-16,span,32,pc::command::choose,id);
            bool hot=enabled && pointer.points_to(pc::command::choose,id);
            paint.fill(left,cy-16,span,32,10,selected?color:canvas::white,
                       selected?.88f:hot?(down?.26f:.17f):.07f);
            paint.label(label,cx,cy,19,selected?canvas::ink:canvas::white,.opacity=enabled?1:.38f,.bold=true);
        };
        enum : int { close_panel, previous_page, next_page, auto_win,
                     first_stage=10, first_bonus=30, first_skin=34, first_unlock=38 };
        static_assert(first_stage+campaign::regular<=first_bonus && first_stage+campaign::holes<=first_bonus);
        control(close_panel,w-37,36,32,"X");
        bool golf=page==campaign::golf_world;
        control(previous_page,44,80,32,"<",.enabled=!busy);
        control(next_page,w-44,80,32,">",.enabled=!busy);
        char title[20];
        auto label=hoshino::text_buffer(title,sizeof title).put("World ").put(page).view();
        paint.label(golf?"Golf":label,w/2,80,23,canvas::white,.bold=true);
        for(unsigned i=0;i<(golf?campaign::holes:campaign::stages(page));++i) {
            char number[8];
            auto index=hoshino::text_buffer(number,sizeof number).put(i+1).view();
            control(first_stage+i,56+56*(i%6),116+38*(i/6),50,index,
                    stage==campaign::board_index(page,i+1),!busy);
        }
        control(auto_win,w/2,231,336,"Auto-win",.selected=true,.enabled=!busy && can_auto_win);
        constexpr std::string_view names[]{"Red","Green","Blue","Yellow"};
        constexpr unsigned colors[]{0xff655b,0x65dc88,0x62bcff,0xffda48};
        constexpr std::string_view skins[]{"Mojo","Atlas","Coconut","Prime"};
        auto section=[&](std::string_view name,float y) {
            paint.label(name,w/2,y,17,canvas::muted,.bold=true);
        };
        section("Infusers",269);
        section("Current Ball",342);
        section("Unlocked",415);
        for(unsigned i=0;i<4;++i) {
            control(first_bonus+i,70+84*i,299,78,names[i],mask&sim::bonus_bit_for(i),.color=colors[i]);
            control(first_skin+i,70+84*i,372,78,skins[i],ball_skin==i);
            if(i) control(first_unlock+i,84+112*(i-1),445,106,skins[i],balls&sim::ball_flag(i));
        }
        if(busy) paint.label("Saving",w/2,478,16,canvas::muted);
        pointer.pointer(x,y,pressed?1:released?2:0,0,1000);
        if(case {auto clicked}=pointer.take(0,1000)) {
            const int id=clicked.row;
            match (id) {
                case close_panel => {open=false;}
                case previous_page => {page=page==1?campaign::golf_world:page-1;}
                case next_page => {page=golf?1:page+1;}
                case auto_win => {result.auto_win=true;open=false;}
                case first_stage ... (first_bonus-1) if (id<first_stage+int(golf?campaign::holes:campaign::stages(page))) => {
                    result.stage=campaign::board_index(page,id-first_stage+1);
                    result.jump=true;open=false;
                }
                case first_bonus ... (first_skin-1) => {result.bonus^=sim::bonus_bit_for(id-first_bonus);}
                case first_skin ... (first_unlock-1) => {result.ball_skin=id-first_skin;}
                case (first_unlock+1) ... (first_unlock+3) => {result.balls^=sim::ball_flag(id-first_unlock);}
                case _ => {}
            }
        }
        if(!open) {
            vertices.resize(base);indices.resize(first);
            active=false;pointer.cancel_press();
            return result;
        }
        for(auto &v:std::span(vertices).subspan(base)) v.alpha*=alpha;
        panels.push_back({nullptr,paint.left,paint.top,w*scale,h*scale,26*scale,alpha});
        commands.push_back({0,0,width,height,0,0,int(panels.size()-1)});
        commands.push_back({0,0,width,height,first,unsigned(indices.size())-first});
        return result;
    }
};
}
