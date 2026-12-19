module mojo.render:hud_game;
import std;
import ibuki;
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
import :scene;
import :draw;
import :hud_golf;


namespace mojo::render {
using namespace aria;

[[=hoshino::hot]] result<void> renderer::hud_pass(const auto &args, hud_setup &setup) const noexcept {
    using namespace sim;
    const auto &[cmd,target,s,b,prev,world,alpha,ui,link,controls]=args;
    auto &[pc,camera,focus,title,world_number,stage_number,target_ms]=setup;
    char stage_digits[8]{};
    auto stage_label = hoshino::text_buffer(stage_digits,sizeof stage_digits).put(stage_number).view();
    auto viewport=layout.hud;
    float gutter=layout.gutter;
    // PC deviation: absolute client positions invert the same viewport
    // and anchor used below. Only the foreground page publishes regions.
    bool pc_labels=controls && !controls->gamepad;
    auto *hits=controls && !controls->debug ? &controls->layout : nullptr;
    auto displayed=ui.displayed();
    if(hits && ui.visible==live::page::busy) {
        hits->cancel_press();
        hits->items.clear();
        hits=nullptr;
    }
    if(hits && !ui.room.browsing() && ui.visible!=live::page::options) live::begin_layout(*hits,world,ui,width,height,viewport[0],viewport[1]);
    using op=pc::command;
    auto region=[&](float x,float y,float w,float h,op action=op::choose,int row=-1,bool repeat=false) {
        if(hits) hits->add(x,y,w,h,action,row,repeat);
    };
    auto anywhere=[&] {region(-gutter,0,640+2*gutter,448);};
    auto pointing=[&](op action) {return hits && hits->points_to(action);};
    pc.hud = draw_mode::sprite;
    pc.sampler=ui_slot;
    pc.projection = viewport;
    // Keep all disc quads in painter order. Long lists spill at a fixed
    // boundary, with no heap allocation or per-glyph command traffic.
    struct [[=hoshino::packed{52, 4}]] quad {
        decltype(pc.model) model,uv;
        decltype(pc.projection) projection;
        unsigned image;
        draw_mode mode;
        float alpha;
    };
    std::inplace_vector<quad,256> quads;
    auto flush=[&] {
        if(quads.empty()) return;
        auto batch=cmd.upload(std::as_bytes(std::span(quads)));
        if(batch) {
            auto run=pc;
            run.address=batch->address;
            run.hud=draw_mode::quad_batch;
            cmd.push(run);
            cmd.draw(6,unsigned(quads.size()));
        } else {
            auto single=pc;
            for(auto &item:quads) {
                single.model=item.model;single.eye=item.uv;single.projection=item.projection;
                single.image=item.image;single.hud=item.mode;single.modulation[3]=item.alpha;
                cmd.push(single);
                cmd.draw(6);
            }
        }
        quads.clear();
    };
    auto enqueue=[&] {
        if(quads.size()==quads.capacity()) flush();
        quads.unchecked_push_back({pc.model,pc.eye,pc.projection,pc.image,pc.hud,pc.modulation[3]});
    };
    auto finish_hud=[&] {flush();cmd.end_rendering();};
    float anchor = 0;
    auto sprite = [&](unsigned id, float x, float y, float u, float v, float w, float h) {
        x += anchor;
        auto &t = textures[id];
        pc.image = t.slot;
        pc.model = {x / 320 - 1, y / 224 - 1, w / 320, h / 224};
        // 3632 contains two full-height arrows and four smaller infuser marks.
        // The red pair occupies rows 0..35. Its second tip extends to column 69.
        float sw=w,sh=h;
        if(id==s.arrows && w==32) { if(u) u=37;sw=u?33:32;sh=36; }
        pc.eye = {u / t.w, v / t.h, sw / t.w, sh / t.h};
        enqueue();
    };
    auto text = [&](unsigned id, float x, float y, std::string_view label, bool centered = false,
                    float scale = 1.f) {
        bool small = id == s.small || id == s.small_dark;
        auto &metrics = small                ? s.small_letters
                        : id == s.menu_dark  ? s.menu_dim
                        : id == s.menu_light ? s.menu_bright
                                             : s.letters;
        float height = small ? 22.f : id == s.menu_dark || id == s.menu_light ? 27.f : 33.f;
        x += anchor;
        if (centered)
            x -= float(metrics.width(label)) * (.5f*scale);
        metrics.layout(label, x, scale, [&](float x, auto g) noexcept {
            auto &t = textures[id];
            pc.image = t.slot;
            pc.model = {x / 320 - 1, y / 224 - 1, g.w * scale / 320, height * scale / 224};
            pc.eye = {float(g.x) / t.w, float(g.y) / t.h, float(g.w) / t.w, height / t.h};
            enqueue();
        });
    };
    // DrawClock 262a90 right-aligns minutes eight pixels before the first colon.
    auto draw_clock = [&](unsigned font, float x, float y, unsigned ms) {
        char digits[12]{};
        auto minutes = hoshino::text_buffer(digits,sizeof digits).put(ms / 60000).view();
        bool small = font == s.small || font == s.small_dark;
        auto &metrics = small ? s.small_letters : s.letters;
        text(font, x - 8 - float(metrics.width(minutes)), y, minutes);
        auto pair = [&](float left, unsigned value) {
            char part[]{':', char('0' + value / 10), char('0' + value % 10)};
            text(font, left, y, {part, 3});
        };
        pair(x, ms / 1000 % 60);
        pair(x + (small ? 41 : 56), ms / 10 % 100);
    };
    auto panel = [&](float x, float y, float w, float h) {
        pc.hud = draw_mode::panel;
        pc.image = textures[s.frame_texture].slot;
        pc.model = {x / 320 - 1, y / 224 - 1, w / 320, h / 224};
        pc.eye = {w, h, 0, 0};
        enqueue();
        pc.hud = draw_mode::sprite;
    };
    auto draw_local_menu=[&] {
        panel(95,116,450,172);
        constexpr std::string_view items[]{"RESUME","OPTIONS","LEAVE"};
        for(unsigned i=0;i<std::size(items);++i) {
            region(100,132+i*44,440,44,op::choose,i);
            text(ui.room.row==i?s.menu_light:s.menu_dark,320,138+i*44,items[i],true);
        }
    };
    if(link && world.flow==phase::playing) {
        for(unsigned i=0;i<sim::players;++i) if((link->visible&(1u<<i)) && !link->other[i].hidden()) {
            auto pos=link->previous[i].position+(link->other[i].position-link->previous[i].position)*alpha;
            auto p=camera.project(pos+point{0,0,28},focus,std::lerp(prev.zoom,world.zoom,alpha));
            // Co-op deviation: project the peer marker through the same
            // gameplay camera before converting to the disc HUD canvas.
            p.y*=layout.world[1]/(camera.vertical*viewport[1]);
            if(p.z>1) sprite(s.emblem,311+320*p.x/p.z,213+224*p.y/p.z,0,37,19,11);
        }
    }
    auto wipe = [&] {
        pc.hud = draw_mode::wipe;
        float t = world.flow == phase::game_complete ? (world.mods.elapsed-300)*.025f :
                  world.flow == phase::title ? world.mods.elapsed*.025f : std::clamp(world.blend,0.f,1.f);
        pc.projection = {1, 1};
        auto rect = [&](float l, float top, float r, float bottom) {
            pc.model = {l / 320 - 1, top / 224 - 1, (r - l) / 320, (bottom - top) / 224};
            enqueue();
        };
        // DrawTransition 25e090 uses overscan coordinates. Extend the
        // outer edges across the full native viewport.
        if (world.flow == phase::retry_close || world.flow == phase::retry_open ||
            world.flow == phase::complete) {
            float edge = std::trunc(665 * t);
            if (transition_type == 1)
                rect(665 - std::trunc(685 * t), 0, 685, 468);
            else if (transition_type == 2)
                rect(0, 468 - std::trunc(488 * t), 665, 468);
            else {
                rect(0, 0, edge, 468);
                if (transition_type >= 3)
                    rect(665 - edge, 0, 665, 468);
            }
        } else
            rect(0, 0, 640 * t, 448);
    };
    if (flyby(world.flow)) {
        auto flow = world.flow;
        if (flow == phase::opening || flow == phase::retry_open)
            wipe();
        else {
            // DrawUpper 27f7a0. The stage plaque fades while the camera approaches.
            float opacity =
                flow == phase::approach ? std::max(0.f, 1 - .045f * world.entry_ticks) : world.blend;
            pc.modulation[3] = opacity;
            if (flow <= phase::world_skip) {
                panel(195, 63, 264, 264);
                sprite(s.plaque[world_number-1], 199, 67, 0, 0, 256, 256);
            } else if (opacity > 0) {
                sprite(s.stage_info[world_number-1], 250, 20, 0, 0, 384, 160);
                text(s.light, 405, 54, "STAGE", true);
                text(s.light, 510, 54, stage_label, true);
                text(s.light, 375, 110, world.record_page ? "RECORD -" : "TARGET -", true, .88f);
                unsigned best = world.result.records[0] ? world.result.records[0] : ui.progress.best_ms;
                if (world.record_page && !best)
                    text(s.dark, 515, 110, " NONE ", true);
                else {
                    unsigned value = world.record_page ? best : target_ms;
                    char clock_text[24];
                    auto end = label_text(clock_text, value / 60000, ":", two_digits{value / 1000 % 60},
                                          ":", two_digits{value / 10 % 100});
                    text(s.light, 470, 110, {clock_text, end}, false, .88f);
                }
            }
        }
        finish_hud();
        return {};
    }
    pc.modulation[3] = 1;
    if (title) {
        // DrawTitleScreen 25f880. The first 62 by 65 texels form the top left corner.
        pc.image = textures[s.corner].slot;
        for (int y : {-1, 1})
            for (int x : {-1, 1}) {
                pc.model = {x < 0 ? -1.f : 516.f / 640, y < 0 ? -1.f : 313.f / 448, 62.f / 320, 65.f / 224};
                pc.eye = {x < 0 ? 0.f : 62.f / 64, y < 0 ? 0.f : 65.f / 128, -x * 62.f / 64, -y * 65.f / 128};
                enqueue();
            }
        // Extend the original black matte into the unused area on wider displays.
        auto matte = [&](float x, float y, float w, float h) {
            pc.model = {x, y, w, h};
            pc.eye = {.04f, .04f, 0, 0};
            enqueue();
        };
        float a = 1 / pc.projection[0], b = 1 / pc.projection[1];
        matte(-a, -b, 2 * a, b - 1 + 14.f / 224);
        matte(-a, 1 - 17.f / 224, 2 * a, b - 1 + 17.f / 224);
        matte(-a, -b, a - 1 + 14.f / 320, 2 * b);
        matte(1 - 14.f / 320, -b, a - 1 + 14.f / 320, 2 * b);
        sprite(s.logo, 482, 30, 0, 0, 128, 64);
        // Co-op deviation: native glass controls composite after the title logo.
        if(ui.show_lobby() || displayed==live::page::options) {finish_hud();return {};}
        if (displayed == live::page::closed && world.flow != phase::golf_setup) {
            if(world.flow==phase::title && !world.mods.elapsed) {
                region(32,354,56,54,op::previous);region(560,354,60,54,op::next);
                region(88,354,472,54);
            }
            sprite(s.arrows, 44, 365, 0, 0, 32, 32);
            sprite(s.arrows, 574, 365, 32, 0, 32, 32);
            constexpr std::string_view choices[]{"SINGLE PLAYER", "ONLINE CO-OP", "LOAD GAME", "OPTIONS", "GOLF"};
            if(world.selection==1) sprite(s.emblem,288,319,0,0,64,36);
            text(s.light, 320, 365, choices[world.selection], true);
            if (world.flow == phase::closing || (world.flow==phase::title && world.mods.elapsed))
                wipe();
            finish_hud();
            return {};
        }
        if(displayed==live::page::notice || displayed==live::page::busy)
            panel(96,114,448,324);
    }
    auto ping_pong = [](unsigned tick_count, unsigned frames, unsigned delay_ms = 60) -> unsigned {
        if (frames <= 1)
            return 0;
        unsigned step = (tick_count * sim::increment) / std::max(1u, delay_ms);
        unsigned cycle = 2 * (frames - 1);
        unsigned pos = step % cycle;
        return pos < frames ? pos : cycle - pos;
    };
    auto draw_embedded = [&](float cx, float y, std::string_view prompt) {
        if(pc_labels) {
            if(prompt.contains("YES") || prompt.contains("CANCEL") || prompt.contains("RESUME")) {
                bool pause=prompt.contains("RESUME"),confirm=prompt.contains("YES");
                auto negative=pause?op::quit:op::dismiss;
                text(pointing(negative)?s.small_dark:s.small,220,y,confirm?"YES":pause?"RESUME":"SELECT",true);
                text(pointing(negative)?s.small:s.small_dark,420,y,confirm?"NO":pause?"QUIT":"BACK",true);
            } else {
                auto caption=prompt.contains("START")?"START":prompt.contains("USE")?"USE":
                    prompt.contains("SELECT")?"SELECT":prompt.contains("{2}")?"BACK":"ENTER";
                bool back=prompt.contains("{2}");
                text(pointing(back?op::choose:op::dismiss)?s.small_dark:s.small,cx,y,caption,true);
            }
            return;
        }
        // Measure the same sequence that is painted. Placeholder bytes
        // have no glyph advance and every embedded button occupies 33 units.
        auto layout_prompt=[&](float x,bool draw) {
            auto line=prompt;
            while(!line.empty()) {
                auto tok=line.find('{');
                auto run=line.substr(0,tok);
                if(!run.empty()) {
                    if(draw) text(s.small,x,y,run);
                    x+=s.small_letters.width(run);
                    if(tok!=line.npos) x-=s.small_letters.letters[s.small_letters.index(run.back())].w;
                }
                if(tok==line.npos || line.size()-tok<3) break;
                unsigned id=unsigned(line[tok+1]-'0');
                float u=id==1?4.f:id==2?32.f:60.f;
                if(draw) sprite(s.buttons,x+7,y-4,u,2,26,26);
                x+=33;
                line.remove_prefix(tok+3);
            }
            return x;
        };
        layout_prompt(cx-layout_prompt(0,false)*.5f,true);
    };
    if (world.flow == phase::golf_setup || campaign::golf(world.goal.stage)) {
        golf_hud(args,setup,anchor,region,anywhere,sprite,text,panel,draw_embedded,draw_local_menu);
        finish_hud();
        return {};
    }
    if(displayed==live::page::options) {finish_hud();return {};}
    bool paused = title || world.flow == phase::paused || world.flow == phase::quitting ||
                  world.flow == phase::confirm;
    if (!paused) {
        anchor = -gutter;
        auto icons = s.icons[world_number-1];
        float trim = world_number%3==2 ? 30.f : 0.f;
        float top = world_number%3==1 ? 38.f : 40.f;
        sprite(icons, 4, top, 184, 48, 72, 188-trim);
        sprite(icons, 4, 226-trim, 1, 38-trim, 183, 219+trim);
        sprite(icons, 73, top+48, 209, 40, 17, 6);
        // DrawSPHUD 2605d0 draws health, turbo and DrawSPPower in that order.
        sprite(s.meter[world.energy.frame()], 4, 343, 0, 0, 187, 94);
        sprite(s.turbo[11 - std::min(11u, unsigned(world.used))], 4, 343, 0, 0, 187, 94);
        sprite(s.status_icons[power].tiles[tile].texture, 82, 376, 0, 0, 64, 64);
        anchor = gutter;
        text(s.dark, 474, 17, "STAGE");
        text(s.dark, 594, 17, stage_label);
        anchor = 0;
        if (world.flow == phase::game_over) {
            text(s.dark, 290, float(world.energy.game_y), "GAME");
            text(s.dark, 290, float(world.energy.over_y), "OVER");
        }
        auto font = world.goal.is_bonus || world.ms <= target_ms ? s.light : s.dark;
        anchor = -gutter;
        draw_clock(font, 50, 12, world.ms);
        // DrawSPBonus 2619f0 overlays pulsing earned infusers on the left HUD orbs.
        if (world.result.bonus) {
            unsigned f = ping_pong(world.tick, 16, 60);
            for (auto &o : orbs)
                if (world.result.bonus & sim::bonus_bit_for(o.color))
                    sprite(s.bonus_icons[o.color][f], o.dx, o.dy, 0, 0, o.w, o.h);
        }
        // DrawBlockCounts 262820 in red, green, blue, yellow and ice order. The digits sit
        // above the earned-infuser animation drawn over the base orb.
        constexpr float count_x[]{41, 41, 41, 39, 44}, count_y[]{177, 238, 115, 53, 300};
        for (unsigned c = 0; c < sim::colors; ++c) {
            char digits[24]{};
            text(s.light, count_x[c], count_y[c], {digits, label_text(digits,unsigned(world.goal.count[c]))}, true);
        }
        // DrawKey 261d90 renders animated key icon at (62, 84) while holding a key.
        if (world.goal.held_key && world.goal.key_hud_mode != 1) {
            float ks = std::lerp(prev.goal.key_scale, world.goal.key_scale, alpha);
            unsigned f = ping_pong(world.tick, 16, 60);
            sprite(s.hud_key_icon[f], 62 - 18.f * (ks - 1.f), 84 - 34.5f * (ks - 1.f), 0, 0, 36.f * ks,
                   69.f * ks);
        }
        anchor = 0;
        // DrawSPHUD 260ca0 Bonus Stage banner for the initial 150 frames of active play.
        if (world.goal.is_bonus && world.flow == phase::playing &&
            target_ms > world.ms && target_ms - world.ms < 150 * sim::increment) {
            panel(170, 122, 405, 120);
            text(s.light, 382, 137, "BONUS STAGE", true);
            text(s.small, 382, 187, "FREE AS MUCH MOJO", true);
            text(s.small, 382, 212, "AS YOU CAN", true);
        }
        if (world.flow == phase::help) {
            auto &lines = s.help_lines[world.goal.stage];
            unsigned rows = unsigned(lines.size());
            while (rows && lines[rows-1].empty())
                --rows;
            panel(120, 122, 475, std::max(200.f, 75.f + rows * s.help_leading));
            text(s.light, 357, 137, "STAGE HELP", true);
            for (unsigned i = 0; i < rows; ++i) {
                std::string_view line = s.help_lines[world.goal.stage][i];
                if(pc_labels) {
                    // PC deviation: only replace the original control references.
                    if(line.contains("RIGHT ANALOG")) line="USE THE MOUSE OR ARROWS TO";
                    if(line.contains("L1 AND R1")) line="WHEEL OR PAGE UP AND DOWN TO";
                    if(line.contains("{9} BUTTON")) line="PRESS SPACE TO TURBO";
                    if(line.contains("{1} BUTTON")) line="F KEY.";
                    if(line.contains("{3} BUTTON")) line="SELECTED WITH THE R KEY.";
                    if(line.contains("{4} BUTTON")) line="USE Q TO BRAKE THE";
                }
                auto width = [&](std::string_view part) { return float(s.small_letters.width(part)); };
                // Text runs separated by {n} icons, centered as one row.
                auto each = [&](auto &&run, auto &&glyph) {
                    std::string_view row = line;
                    for (auto token = row.find('{'); token != row.npos; token = row.find('{')) {
                        run(std::string_view(row.data(), token));
                        auto end = row.find('}', token);
                        unsigned id{};
                        std::from_chars(row.data()+token+1,row.data()+end,id);
                        glyph(help_sprite(world_number,id));
                        row.remove_prefix(end+1);
                    }
                    run(row);
                };
                float total = 0, y = 187 + s.help_leading * i;
                each([&](std::string_view part) { total += width(part); },
                     [&](const help_glyph &g) { total += g.w + g.dx; });
                float x = 357 - total * .5f;
                each(
                    [&](std::string_view part) {
                        text(s.small, x, y, part);
                        x += width(part);
                    },
                    [&](const help_glyph &g) {
                        sprite(g.atlas == 3634 ? s.buttons : g.atlas==3684 ? s.middle_icons : g.atlas==3685 ? s.late_icons : s.help_icons, x + g.dx, y + g.dy, g.u, g.v, g.w, g.h);
                        x += g.w + g.dx;
                    });
            }
        }
    } else if (world.flow == phase::paused && displayed != live::page::options && displayed != live::page::slots && displayed != live::page::confirm) {
        // DrawMenu 267a90 suppresses both pause panels while confirming.
        panel(95, 15, 450, 100);
        panel(95, 114, 450, 326);
        char world_title[16]{};
        auto world_end = label_text(world_title, "WORLD  ", world_number);
        text(s.menu_light, 215, 30, {world_title, world_end}, true);
        char stage_title[16]{};
        auto stage_end = label_text(stage_title, "STAGE  ", stage_label);
        text(s.menu_light, 415, 30, {stage_title, stage_end}, true);
        text(s.small, 115, 70, "TIME");
        draw_clock(s.small, 212, 70, world.ms);
        text(s.small, 315, 70, "TARGET");
        draw_clock(world.ms > target_ms ? s.small_dark : s.small, 453, 70, target_ms);
    }
    using live::page;
    if(ui.room.local_menu && displayed==page::closed) {
        draw_local_menu();
        finish_hud();return {};
    }
    match (ui.room.local_menu?phase::paused:world.flow) {
        case phase::quitting => {
            panel(95, 168, 450, 106);
            text(s.light, 320, 184, "QUIT GAME?", true);
            draw_embedded(320,232,"{1} YES    {3} NO");
            region(95,224,225,44);region(320,224,225,44,op::dismiss);
        }
        case phase::title or phase::closing or phase::golf_setup or phase::paused => {
            if (displayed == page::closed) {
                auto &options=pause_menu::labels;
                for (unsigned i = 0; i < std::size(options); ++i) {
                    // Co-op deviation: close the gaps left by Load and Delete.
                    if(!pause_menu::available(i,ui.room.online())) continue;
                    unsigned row=i-(ui.room.online()?unsigned(i>1)+unsigned(i>3):0);
                    float y = 263.f + (float(row)-(ui.room.online()?2.f:3.f))*(ui.room.online()?62:42);
                    if(!ui.room.online() || ui.room.owner) region(100,y-2,440,35,op::choose,i);
                    text(world.selection == i ? s.menu_light : s.menu_dark, 320, y, options[i], true);
                    if (world.selection == i)
                        sprite(s.cursor, 165, y + 5, 0, 0, 24, 21);
                }
            } else if (displayed == page::slots || displayed == page::confirm) {
                // StartLoadGameOverlay / DrawFileList. Native saves replace
                // the card selector. Keep the original six-row viewport.
                panel(65,38,510,126);
                if(displayed==page::slots) panel(65,174,510,256);
                text(s.light,320,45,ui.op==save::action::erase ? "DELETE GAME" :
                                    ui.op==save::action::load ? "LOAD GAME" : "SAVE GAME",true);
                text(s.small,320,81,"MOJO/SAVES",true);
                text(s.menu_light,320,114,"SINGLE PLAYER",true);
                constexpr float rows[]{38,68,98,127,157,187};
                unsigned first=ui.first_slot;
                // Keep slot labels clear of the translucent confirmation.
                for (unsigned row=0;displayed==page::slots && row<6 && first+row<ui.slot_count();++row) {
                    unsigned i = first+row;
                    float y = 174+rows[row];
                    if(ui.op==save::action::write || (ui.occupied&(1u<<i)))
                        region(70,y-4,500,29,op::choose,i);
                    auto font = ui.slot==i ? s.small : s.small_dark;
                    if (ui.slot==i) sprite(s.cursor,75,y,0,0,24,21);
                    char name[48];
                    char prefix[16];
                    auto stop = i == save::slots ? label_text(prefix, "AUTO  ") : label_text(prefix, i+1, "  ");
                    std::string_view slot_label{prefix, stop};
                    auto n = ui.stages[i];
                    auto end = n ? label_text(name, slot_label, "WORLD ", two_digits{campaign::world(n-1)},
                                              " STAGE ", two_digits{campaign::number(n-1)})
                                 : label_text(name, slot_label, ui.occupied & (1u<<i) ? "FILE ERROR" : "EMPTY");
                    text(font,98,y,{name,end},false,.78f);
                    if (ui.occupied & (1u<<i)) text(font,350,y,ui.dates[i].data(),false,.78f);
                }
                if (displayed == page::confirm) {
                    panel(95,168,450,106);
                    text(s.light,320,181,ui.op==save::action::erase ? "DELETE?" : "OVERWRITE?",true);
                    draw_embedded(320,232,"{1} YES    {3} NO");
                    region(95,224,225,44);region(320,224,225,44,op::dismiss);
                } else {
                    draw_embedded(320,394,"{1} SELECT    {3} CANCEL");
                    region(80,388,240,38);region(320,388,240,38,op::dismiss);
                }
            } else {
                std::string_view label =
                    displayed == page::busy       ? "PLEASE WAIT"
                                                     : ui.notice;
                if(displayed==page::notice) anywhere();
                text(s.light, 320, 212, label, true);
            }
        }
        case phase::game_complete => {
            if (world.mods.elapsed < 300) {
                panel(77,124,490,200);
                text(s.light,322,139,"CONGRATULATIONS!",true);
                text(s.light,322,184,"YOU WIN",true);
                text(s.light,322,249,"GOLF MODE UNLOCKED",true);
            } else wipe();
        }
        case phase::world_complete or phase::ball_select => {
            constexpr std::string_view names[]{"MOJO", "ATLAS BALL", "COCONUT BALL", "PRIME BALL"};
            constexpr std::string_view rewards[]{"ATLAS BALL","UNLIMITED TURBO","SEE HIDDEN MOJO BARRIERS",
                "COCONUT BALL","DEMAGNETIZE POWER","BREAK ANY COLORED BLOCK",
                "PRIME BALL","ADVERSITY SHIELD","KILL ENEMY HAZARDS AND BALLS"};
            if (world.flow == phase::ball_select) {
                panel(135,62,370,320);
                text(s.light,320,84,"BALL SELECTION",true);
                region(170,320,300,46,op::dismiss);
                if(world.mods.bonus) {
                    region(260,125,120,110);region(175,150,66,60,op::previous);
                    region(402,150,66,60,op::next);region(145,278,350,40);
                }
                sprite(s.balls[world.selection],280,140,0,0,80,80);
                text(s.small,320,236,world.mods.bonus ? names[world.selection] : "NO BALLS UNLOCKED",true);
                if (world.mods.bonus) {
                    sprite(s.arrows,192,165,0,0,32,32);
                    sprite(s.arrows,417,165,32,0,32,32);
                    draw_embedded(320,287,"{1} TO SELECT BALL");
                }
                draw_embedded(320,330,"{2} TO CONTINUE");
            } else if (world.mods.elapsed < 200) {
                panel(77,140,490,146);
                char line[32];
                auto end = label_text(line,"WORLD ",world_number-1," COMPLETE");
                text(s.light,322,174,{line,end},true);
                draw_embedded(322,225,"{1} TO CONTINUE");
            } else if (world.mods.award) {
                unsigned index = std::countr_zero(world.mods.award)-4;
                panel(77,72,490,230);
                text(index%3 ? s.small : s.light,322,88,
                     index%3 ? "BONUS BALL POWER-UP UNLOCKED" : "BONUS BALL UNLOCKED",true);
                sprite(s.balls[index/3+1],267,157,0,0,80,80);
                text(s.small,322,245,rewards[index],true);
            }
        }
        case phase::infuser_select => {
            auto avail = sim::available_infusers(world.result.bonus);
            unsigned f = ping_pong(world.tick, 16, 60);
            anchor = -gutter;
            unsigned char sel = avail.empty() ? 4
                                    : avail[std::min<unsigned>(world.goal.bonus_cursor, avail.size() - 1)];
            for (auto &o : orbs) {
                if (world.result.bonus & sim::bonus_bit_for(o.color)) {
                    region(o.dx-7-gutter,o.dy-1,116,o.h+2,op::choose,o.color);
                    sprite(s.bonus_icons[o.color][f], o.dx, o.dy, 0, 0, o.w, o.h);
                    if (o.color == sel)
                        sprite(s.arrows, 86, o.ay, o.au, o.av, 28, 32);
                }
            }
            anchor = 0;
            panel(170, 72, 430, 200);
            text(s.light, 385, 87, "INFUSER SELECTION", true);
            region(172,212,425,46,op::dismiss);
            if(!avail.empty()) region(172,162,425,46);
            if (avail.empty()) {
                text(s.small, 379, 172, "NO INFUSERS EARNED", true);
                draw_embedded(359, 222, "{2} TO CONTINUE");
            } else {
                draw_embedded(359, 172, "{1} TO USE INFUSER   ");
                draw_embedded(359, 222, "{2} TO CONTINUE");
            }
        }
        case phase::confirm => {
            // Co-op deviation: the guest can restart after exhaustion, never end the run.
            if(ui.room.online() && !ui.room.owner) {
                panel(95,168,450,106);
                text(s.light,320,204,"RETRY",true);
                region(176,191,288,58);
                finish_hud();return {};
            }
            // UpdateYesNoRetryOverlay 27a3a0 and DrawOverlayGraphic 2670e0.
            panel(95, 168, 450, 106);
            text(s.small, 320, 183, "WOULD YOU LIKE TO RETRY", true);
            text(s.small, 320, 208, "THE STAGE?", true);
            region(95,233,225,40);region(320,233,225,40,op::dismiss);
            draw_embedded(260, 241, "      {1} YES        {2} NO");
        }
        case phase::retry_close => {
            wipe();
        }
        case phase::complete => {
            const auto &r = world.result;
            if (r.step == result_step::reward) {
                panel(155, 72, 430, 200);
                text(s.dark, 370, 87, "CONGRATULATIONS!", true);
                text(s.dark, 370, 122, "TARGET TIME BESTED", true);
                if (r.award < 4) {
                    constexpr std::string_view awards[]{"RED INFUSER", "GREEN INFUSER", "BLUE INFUSER",
                                                        "YELLOW INFUSER"};
                    text(s.small, 370, 172, "YOUR REWARD IS", true);
                    text(s.small, 370, 206, awards[r.award], true);
                } else {
                    text(s.small, 370, 172, "COMPLETE THE WORLD WITH", true);
                    text(s.small, 370, 197, "ALL BONUS INFUSERS TO", true);
                    text(s.small, 370, 222, "EARN AN AWARD", true);
                }
            }
            if (r.step == result_step::arrival || r.step == result_step::departure ||
                (r.step == result_step::reward && !r.delay)) {
                auto mix = [&](int a, int b) { return std::lerp(float(a), float(b), alpha); };
                text(s.dark, mix(prev.result.stage_x, r.stage_x), mix(prev.result.stage_y, r.stage_y), "STAGE");
                text(s.dark, mix(prev.result.complete_x, r.complete_x), mix(prev.result.complete_y, r.complete_y),
                     "COMPLETE");
            }
            // Co-op deviation: show the team's clear time instead of
            // pretending to rank the result against solo records.
            if (ui.room.online() && r.step==result_step::times && r.delay<200) {
                text(s.light,320,166,"TIME",true);
                draw_clock(s.light,307,215,world.ms);
            } else if (r.step == result_step::times && r.delay < 200) {
                bool flash = r.flash < 10;
                if (r.rank == 3 || flash)
                    text(s.light, 244, 152, r.rank == 3 ? "BEST TIMES" : "NEW RECORD!");
                for (unsigned i = 0; i < 3; ++i) {
                    char line[]{char('1' + i), '.', ')'};
                    float y = 202 + 35 * i;
                    text(s.light, 244, y, {line, 3});
                    if (!r.records[i])
                        text(s.light, 294, y, "--EMPTY--");
                    else if (i != r.rank || flash)
                        draw_clock(s.light, 344, y, r.records[i]);
                }
            }
            if (r.step == result_step::wipe)
                wipe();
        }
        case phase::playing or phase::advance or phase::quit or phase::retry_open or phase::opening or
             phase::world_in or phase::world_hold or phase::world_out or phase::world_skip or phase::stage_in or
             phase::stage_hold or phase::approach or phase::help or phase::game_over or phase::golf_card or
             phase::golf_finish => {}
    }
    finish_hud();
    return {};
}
}
