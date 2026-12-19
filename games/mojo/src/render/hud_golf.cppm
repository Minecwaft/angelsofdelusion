module mojo.render:hud_golf;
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


namespace mojo::render {
using namespace aria;

[[=hoshino::hot]] void renderer::golf_hud(const draw_args &args, const hud_setup &setup, float &anchor,
    auto &region, auto &anywhere, auto &sprite, auto &text, auto &panel,
    auto &draw_embedded, auto &draw_local_menu) const noexcept {
    using namespace sim;
    using op = pc::command;
    const auto &s=args.s;
    const auto &world=args.world;
    const auto &ui=args.ui;
    auto displayed=ui.displayed();
    const bool pc_labels=args.controls && !args.controls->gamepad;
    const float gutter=layout.gutter;
    const auto world_number=setup.world_number, stage_number=setup.stage_number;
    auto &g = world.golf;
    auto label = [&](float x, float y, std::string_view fmt, unsigned value) {
        char line[64];
        auto end = label_text(line, fmt, value);
        text(s.small,x,y,{line,end},true);
    };
    if (world.flow == phase::golf_setup) {
        panel(65,130,510,188);
        text(s.light,320,150,"GOLF",true);
        label(320,210,"PLAYERS  ",g.players);
        sprite(s.arrows,176,201,0,0,32,32);
        sprite(s.arrows,432,201,32,0,32,32);
        draw_embedded(320,265,"{1} TO START");
        region(160,194,64,50,op::previous);region(415,194,64,50,op::next);
        region(208,255,224,42);region(224,194,191,50,op::next);
        text(s.small,320,342,"BACK",true);region(220,334,200,42,op::dismiss);
    } else if (world.flow==phase::golf_finish && world.selection) {
        bool all=world.mods.award==3;
        panel(77,20,490,200);
        text(s.light,322,35,"BONUS AWARD!",true);
        text(s.small,322,80,all ? "YOU BROKE 30!  GREAT!!" : "BETTER THAN PAR!",true);
        text(s.small,322,140,all ? "BONUS BALLS AND POWER-UPS" : "BONUS BALLS AND ONE",true);
        text(s.small,322,165,all ? "UNLOCKED FOR SINGLE PLAYER" : "POWER-UP EACH UNLOCKED",true);
        if (!all) text(s.small,322,190,"FOR SINGLE PLAYER",true);
        anywhere();draw_embedded(322,365,"{1} TO CONTINUE");
    } else if (world.flow == phase::golf_card || world.flow == phase::golf_finish) {
        panel(36,8,568,432);
        bool done = world.flow == phase::golf_finish;
        text(s.light,320,18,done ? "FINAL STANDINGS" : "SCORECARD",true);
        sprite(s.arrows,62,17,0,0,32,32);sprite(s.arrows,546,17,32,0,32,32);
        region(48,10,62,48,op::previous);region(530,10,62,48,op::next);
        region(150,394,340,42);
        text(s.small,94,65,"HOLE",true);
        text(s.small,185,65,"PAR",true);
        for (unsigned p=0;p<g.players;++p)
            label(262+90*p,65,"P",p+1);
        for (unsigned row=0;row<9;++row) {
            unsigned i=g.page*9+row;
            float y=94+row*27;
            label(94,y,"",i+1);
            label(185,y,"",sim::golf_round::par[i]);
            for (unsigned p=0;p<g.players;++p)
                if (g.scores[i][p]) label(262+90*p,y,"",g.scores[i][p]);
        }
        text(s.small,110,342,"TOTAL",true);
        for (unsigned p=0;p<g.players;++p) label(262+90*p,342,"",g.total(p));
        if (done) {
            char winners[48];
            char *last;
            unsigned mask=0;
            for (unsigned p=0;p<g.players;++p)
                if (g.total(p)==g.total(g.player)) mask|=1u<<p;
            last = label_text(winners, std::popcount(mask)>1 ? "WINNERS PLAYER" : "WINNER PLAYER");
            for (unsigned p=0;p<g.players;++p)
                if (mask&(1u<<p)) { *last++ = ' '; *last++ = char('1' + p); }
            text(s.small,320,374,{winners,last},true);
        }
        draw_embedded(320,403,"{1} TO CONTINUE");
    } else if(g.paused && ui.golf_confirm) {
        panel(95,168,450,106);
        text(s.light,320,184,"QUIT GAME?",true);
        draw_embedded(320,232,"{1} YES    {3} NO");
        region(95,224,225,44);region(320,224,225,44,op::dismiss);
    } else if (g.paused) {
        panel(95,150,450,150);
        text(s.light,320,162,"PAUSED",true);
        draw_embedded(320,220,"{1} RESUME   {3} QUIT");
        region(96,208,224,48);region(320,208,224,48,op::quit);
        text(s.small,320,264,"SCORECARD",true);region(160,256,320,40,op::card);
    } else {
        anchor=-gutter;
        // DrawGolfHUD and DrawScores use the per-player difference
        // from par through the last completed hole.
        auto hud = s.icons[world_number-1];
        sprite(hud,4,15,123,0,133,256);
        char number[16];
        auto digits = [&](unsigned font,float x,float y,unsigned n) {
            text(font,x,y,{number,label_text(number,n)},true);
        };
        digits(s.light,104,24,stage_number);
        for (unsigned p=0;p<g.players;++p) {
            auto font = p==g.player ? s.small : s.small_dark;
            float y = 66+51*p;
            text(font,42,y,"BALL",true);
            digits(font,42,y+22,p+1);
            int delta=0;
            for (unsigned i=0;i<stage_number;++i)
                if (g.scores[i][p]) delta+=int(g.scores[i][p])-int(sim::golf_round::par[i]);
            if (!delta) text(font,106,y+15,"E",true);
            else if (delta>=100) text(font,106,y+15,"XX",true);
            else text(font,106,y+15,{number,label_text(number,delta>0?"+":"",delta)},true);
        }
        sprite(s.golf_faces[g.player],11,312,0,0,128,128);
        for (unsigned i=0;i<2;++i) {
            auto &strip = s.animations[2+i];
            unsigned degrees = i ? 180 : 90;
            unsigned step = std::max(1u,degrees/unsigned(strip.size()));
            auto index = std::min(strip.size()-1,std::size_t(i ? g.aim*180 : g.meter)/step);
            sprite(strip[index],11,i ? 280 : 312,0,0,128,i ? 40 : 128);
        }
        anchor=gutter;
        auto end = label_text(number,"STROKE ",std::min(10u,g.strokes[g.player]+1));
        text(s.light,540,15,{number,end},true);
        sprite(hud,490,385,7,5,75,34);
        digits(s.light,608,387,sim::golf_round::par[stage_number-1]);
        anchor=0;
        if (world.mods.elapsed && !world.skip_help) {
            panel(120,122,475,200);
            text(s.light,357,137,"STAGE HELP",true);
            unsigned row=0;
            // PC deviation: replace only hole 1's pad instructions with mouse controls. Later holes have distinct tips.
            if(pc_labels && world.goal.stage==campaign::count) {
                text(s.small,357,187,"MOUSE TO AIM",true);
                text(s.small,357,212,"HOLD AND RELEASE LEFT CLICK",true);
                text(s.small,357,237,"OR S THEN W",true);
            } else for (auto &line : s.help_lines[world.goal.stage]) {
                if (line.empty()) break;
                float scale=std::min(1.f,445.f/s.small_letters.width(line));
                text(s.small,357,187+row++*25,line,true,scale);
            }
        } else if (g.notice) {
            auto msg = g.holed ? "HOLE-IN-ONE!!" : "STROKE LIMIT!!";
            text(s.dark,324,142,msg,true);
            text(s.light,322,140,msg,true);
            if (!g.holed) {
                char line[32];
                auto last = label_text(line,"PLAYER ",g.player+1," PICKS UP BALL");
                text(s.small_dark,324,177,{line,last},true);
                text(s.small,322,175,{line,last},true);
            }
        } else if (!(g.placed & (1u<<g.player))) {
            // Center the tee picker in the free space beside the player
            // panel at 4:3. Its pointer regions move with the artwork.
            float offset=std::max(0.f,140-gutter)*.5f;
            anchor=offset;
            text(s.light,320,140,"SELECT START POSITION",true);
            draw_embedded(320,190,"{1} TO SELECT");
            sprite(s.arrows,120,183,0,0,32,32);sprite(s.arrows,488,183,32,0,32,32);
            region(108+offset,175,56,50,op::previous);region(476+offset,175,56,50,op::next);
            region(164+offset,175,312,50);
            text(s.small,320,248,"SCORECARD",true);region(190+offset,240,260,44,op::card);
            anchor=0;
        }
    }
    if(ui.room.local_menu && displayed==live::page::closed) {
        draw_local_menu();
        return;
    }
    if(world.flow==phase::paused && ui.room.online() && displayed==live::page::closed) {
        panel(95,116,450,172);
        text(s.light,320,128,"PAUSED",true);
        unsigned shown=0;
        for(unsigned i=0;i<pause_menu::count;++i) {
            if(!pause_menu::available(i,true,true)) continue;
            float y=160+shown++*48;
            region(100,y-12,440,44,op::choose,i);
            text(ui.room.cursor==i?s.menu_light:s.menu_dark,320,y,pause_menu::labels[i],true);
        }
        return;
    }
}
}
