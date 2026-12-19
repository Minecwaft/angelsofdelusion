export module mojo.lobby;
import hoshino;
import std;
import miyu;
import mojo.live;
import mojo.input;
import mojo.online;
import mojo.campaign;
import mojo.save;

export namespace mojo::ui {
using namespace miyu;
// Co-op deviation: native title controls use atlas metrics only. No ImGui window,
// input state, per-frame strings or separate GPU resources belong to the lobby.
inline void draw_lobby(draw_list &list,live::menu &menu,unsigned width,unsigned height,
                       float dt,pc::interface *mouse=nullptr) noexcept {
    using live::choice;
    using live::lobby;
    using online::status;
    auto &room=menu.room;
    auto &indices=list.storage->indices;
    // At most 16 controls, 48 rounded fills and 512 glyphs. Leave debug data intact.
    if(!width || !height || !room.browsing() || !miyu::draw_guard(list,3)) return;
    unsigned first=unsigned(indices.size());
    live::lobby_layout layout(menu);
    int panel_index=int(list.panels.size());
    auto paint=room.tabs()
        ? canvas::glass(list,width,height,512,layout.height,
                        {live::lobby_layout(menu,lobby::host).height,live::lobby_layout(menu,lobby::join).height})
        : canvas::glass(list,width,height,512,layout.height);
    if(mouse) for(auto &c:layout.items) if(c.enabled) {
        auto t=c.id.target();
        paint.bind(*mouse,c.x,c.y,c.w,c.h,t.op,t.row);
    }
    constexpr float text_left=52;
    constexpr unsigned red=0xff9383;
    auto campaign=[&](unsigned n,float y,bool title) {
        char world[]="World 00",stage[]="Stage 00";
        auto digits=[](char *p,unsigned value) {p[6]=char('0'+value/10);p[7]=char('0'+value%10);};
        digits(world,campaign::world(n-1));digits(stage,campaign::number(n-1));
        if(title) {
            paint.column(world,240,y,26,canvas::white,1,1,true);
            paint.column(stage,272,y,26,canvas::white,1,-1,true);
            paint.fill(254,y-2,4,4,2,canvas::amber,1);
        } else {
            paint.column(world,314,y,20,canvas::muted);
            paint.column(stage,460,y,20,canvas::muted);
        }
    };
    auto approach=[&](float &value,bool on) {
        return miyu::smooth_approach(value,on,dt);
    };
    room.copied=std::max(0.f,room.copied-dt);
    room.phase=std::fmod(room.phase+dt,1.4f);
    float pulse=.55f+.4f*std::cos(room.phase*4.488f);
    bool connected=room.link==status::connected;
    float admitted=approach(room.admission,connected);
    if(room.tabs()) {
        float tab=approach(room.tab,room.screen==lobby::join);
        paint.fill(32,79,448,1,.5f,canvas::white,.15f);
        paint.fill(104+224*tab,77,80,4,2,canvas::amber,1);
    } else if(room.screen==lobby::waiting) {
        if(room.selected.kind==choice::golf) paint.label("GOLF",256,49,26,canvas::white,1,0,true);
        else campaign(room.selected.kind==choice::fresh?1:menu.stages[room.selected.slot],49,true);
        bool registered=connected || room.link==status::waiting;
        for(bool guest:{false,true}) {
            float y=guest?137:99;
            bool ready=guest?connected:registered;
            paint.fill(48,y-6,12,12,6,ready?0x77e4b2:canvas::amber,ready?1:pulse);
            paint.label(guest?"Guest":"Host",76,y,21,canvas::white,1,-1,true);
            paint.label(room.link==status::failed?"Offline":ready?"Connected":guest?"Waiting":
                  room.link==status::registering?"Registering":"Connecting",
                  460,y,20,canvas::muted,1,1);
        }
    } else {
        for(int i=-1;i<=1;++i) paint.fill(251+i*22,57,10,10,5,connected?0x77e4b2:canvas::amber,
            connected?1:.58f+.4f*std::cos(room.phase*4.488f-i));
        paint.label(connected?"Connected":"Connecting",256,101,26,canvas::white,1,0,true);
        if(connected) paint.label("Waiting",256,138,20,canvas::muted,admitted);
    }
    if(layout.saves_y) paint.label("SAVES",text_left,layout.saves_y,16,canvas::muted,1,-1,true);
    if(layout.error_y) paint.label(room.error.substr(0,32),256,layout.error_y,19,red);
    room.focus=layout.navigate(room.focus);
    for(auto &c:layout.items) {
        auto k=c.id.kind;
        bool tab=k==choice::host || k==choice::join;
        bool active=tab && (k==choice::host)==(room.screen==lobby::host);
        bool hover=mouse && mouse->focused==c.id.target();
        bool pressed=mouse && mouse->armed==c.id.target();
        bool focus=room.focus==c.id && !(mouse && mouse->focused && !hover);
        float hot=approach(room.highlight[unsigned(k)+c.id.slot],c.enabled && (hover || focus));
        float y=c.y+c.h/2;
        bool primary=k==choice::fresh || k==choice::golf || k==choice::paste || (k==choice::start && connected);
        float alpha=c.enabled?1:.4f;
        if(tab && hot>0) paint.fill(c.x,c.y,c.w,c.h,10,canvas::amber,pressed?.24f:.09f*hot);
        if(!tab && (hover || focus || primary || k!=choice::back || hot>0))
            paint.button(c.x,c.y,c.w,c.h,hot,primary,focus,hover,pressed,
                         alpha*(k==choice::start?.7f+.3f*admitted:1));
        if(k==choice::slot) {
            char name[]="Slot 1";name[5]+=char(c.id.slot);
            paint.column(c.id.slot==save::slots?"Auto":name,text_left,y,20,canvas::white,alpha,-1,true);
            if(auto n=menu.stages[c.id.slot]) campaign(n,y,false);
            else paint.column("Corrupt",460,y,20,red);
            continue;
        }
        auto text=match(k) -> std::string_view {
            case choice::host => "HOST";
            case choice::join => "JOIN";
            case choice::fresh => menu.displayed()==live::page::busy?"Loading":"New Game";
            case choice::golf => "Golf";
            case choice::paste => "Paste & Join";
            case choice::copy => room.copied>0?"Copied":"Copy Invite";
            case choice::start => room.starting || menu.displayed()==live::page::busy?"Loading":"Start";
            case choice::retry => "Retry";
            case choice::back => room.screen==lobby::connecting?"Cancel":"Back";
            case choice::slot or choice::none => "";
        };
        if(tab) paint.tab(text,c.x+c.w/2,y,21,active,hover);
        else paint.label(text,c.x+c.w/2,y,23,primary?canvas::ink:canvas::white,alpha,0,true);
    }
    // Keep developer windows on top even if Insert toggles mid-click.
    list.commands.insert(list.commands.begin(),command{0,0,width,height,first,unsigned(indices.size())-first});
    list.commands.insert(list.commands.begin(),command{0,0,width,height,0,0,panel_index});
}

inline void draw_options(draw_list &list,live::menu &menu,unsigned width,unsigned height,
                         float dt,pc::interface *mouse=nullptr) noexcept {
    using enum pc::command;
    auto &state=menu.settings;
    auto &indices=list.storage->indices;
    if(!width || !height || !miyu::draw_guard(list,3)) return;
    unsigned first=unsigned(indices.size());
    struct device_label {unsigned index;float cy;};
    std::inplace_vector<device_label,live::dropdown::capacity+1> device_labels;
    auto &popup=state.list;
    float anchor{};
    bool confirm=state.transition==live::change::confirm;
    bool gameplay=state.tab==save::category::gameplay;
    const unsigned rows=menu.rows();
    auto page_height=[&](save::category page) {
        return 182.f+menu.rows(page)*60+(page==save::category::gameplay?36:0);
    };
    float w=confirm?420.f:704.f,h=confirm?200.f:page_height(state.tab);
    if(popup && popup.kind==save::widget::antialiasing) h+=popup.visible()*40;
    int glass=int(list.panels.size());
    auto paint=confirm?canvas::glass(list,width,height,w,h):
        canvas::glass(list,width,height,w,h,{page_height(save::category::display),
            page_height(save::category::graphics),page_height(save::category::audio),
            page_height(save::category::gameplay)});
    auto bind=[&](float l,float t,float a,float b,pc::command op,int row,float offset=0,float size=0) {
        if(mouse && (!popup || op==pick || op==scrollbar))
            paint.bind(*mouse,l,t,a,b,op,row,offset,size);
    };
    auto light=[&](unsigned i) {
        float &v=state.hot[i];
        return miyu::smooth_approach(v,i==menu.option,dt);
    };
    auto button=[&](std::string_view name,float cx,unsigned row,bool primary) {
        float cy=h-52,hot=light(row);
        bind(cx-80,cy-24,160,48,choose,int(row));
        bool hover=mouse && mouse->points_to(choose,int(row));
        bool pressed=hover && mouse->armed==mouse->focused;
        paint.button(cx-80,cy-24,160,48,hot,primary,row==menu.option,hover,pressed);
        paint.label(name,cx,cy,22,primary?canvas::ink:canvas::white,1,0,true);
    };
    if(confirm) {
        char seconds[16];
        auto time=hoshino::text_buffer(seconds,sizeof seconds).put(int(std::ceil(state.seconds))).view();
        paint.label("Keep Display?",w/2,43,25,canvas::white,1,0,true);
        paint.label(time,w/2,87,26,canvas::amber,1,0,true);
        button("Keep",120,0,true);button("Revert",300,1,false);
    } else {
        constexpr std::string_view tabs[]{"DISPLAY","GRAPHICS","AUDIO","GAMEPLAY"};
        paint.fill(32,78,640,1,.5f,canvas::white,.16f);
        for(unsigned i=0;i<4;++i) {
            bool current=unsigned(state.tab)==i;
            bool hovered=mouse && mouse->points_to(tab,int(i));
            bind(32+160*i,16,160,62,tab,int(i));
            paint.tab(tabs[i],112+160*i,46,20,current,hovered);
            if(current) paint.fill(68+160*i,76,88,4,2,canvas::amber,1);
        }
        auto value_label=[&](save::widget kind,unsigned value,float cy,bool enabled) {
            using enum save::widget;
            char storage[64];
            hoshino::text_buffer text(storage,sizeof storage);
            std::string_view name;
            match(kind) {
            case mode => name=value?"Windowed":"Borderless";
            case antialiasing => name=save::aa_names[value];
            case resolution => {
                auto &sizes=state.displays.sizes[1];
                if(!enabled || value>=sizes.size()) name="Native";
                else name=text.put(sizes[value].w).put(" x ").put(sizes[value].h).view();
            }
            case endpoint => {
                if(state.label_image!=~0u) {device_labels.push_back({value,cy});return;}
                if(!value) name="System Default";
                else if(value>state.outputs.size()) name="Disconnected";
                else name=text.put(value).view();
            }
            case rate => {
                if(!value) name="Unlimited";
                else if(value==1) name="Refresh Rate";
                else name=text.put(save::rates[value]).view();
            }
            case toggle or slider or aspect => return;
            }
            paint.label(name,462,cy,21,enabled?canvas::white:canvas::muted,enabled?1:.5f,0,true);
        };
        if(gameplay) paint.label("Invert Camera",48,112+60*(rows-2),18,canvas::muted,1,-1,true);
        menu.fields([&](const save::setting &field,unsigned row,unsigned value) {
            using enum save::widget;
            float cy=124+row*60+(gameplay && row>=rows-2?36:0),hot=light(row);
            bool enabled=state.enabled(field.kind);
            if(!enabled) hot=0;
            paint.fill(32,cy-26,640,52,12,hot?canvas::amber:canvas::white,.04f+.11f*hot);
            paint.column(field.label,52,cy,21,enabled?canvas::white:canvas::muted,enabled?1:.5f,-1,true);
            if(field.kind==toggle) {
                bind(32,cy-26,640,52,adjust,int(row));
                paint.toggle(598,cy,value!=0);
                return;
            }
            if(field.kind==save::widget::slider) {
                float f=float(value-field.low)/(field.high-field.low);
                bind(32,cy-26,266,52,choose,int(row));
                bind(298,cy-26,286,52,pc::command::slider,int(row));
                paint.slider(298,cy,286,f);
                char text[16];
                paint.label(hoshino::text_buffer(text,sizeof text).put(value).view(),644,cy,21,canvas::amber,1,1,true);
                return;
            }
            if(field.kind==aspect) {
                bind(32,cy-26,436,52,previous,int(row));bind(468,cy-26,204,52,next,int(row));
                paint.selector(468,cy,336);
                constexpr std::string_view ratios[]{"Auto","4:3","16:9","16:10","21:9"};
                static_assert(std::size(ratios)==std::meta::enumerators_of(^^save::ratio).size());
                paint.label(ratios[value<std::size(ratios)?value:0],468,cy,21,canvas::white,1,0,true);
                return;
            }
            if(enabled) bind(32,cy-26,640,52,choose,int(row));
            bool expanded=popup && popup.kind==field.kind;
            if(expanded) anchor=cy+25;
            paint.dropdown(288,cy,368,expanded,enabled);
            value_label(field.kind,state.choices(field.kind,value).selected,cy,enabled);
        });
        bool dirty=menu.dirty_display();
        button("Back",dirty?262:352,rows,false);
        if(dirty) button("Apply",442,rows+1,true);
        if(popup) {
            // Let the list edge fall between underlying controls.
            float row_height=popup.kind==save::widget::mode?52.f:
                popup.kind==save::widget::resolution?45.f:popup.kind==save::widget::rate?38.f:40.f;
            float extent=popup.visible()*row_height;
            paint.fill(287,anchor-1,370,extent+14,13,canvas::amber,.9f);
            paint.fill(288,anchor,368,extent+12,12,canvas::ink,1);
            for(unsigned i=0;i<popup.visible();++i) {
                unsigned index=popup.first+i;
                float cy=anchor+6+(i+.5f)*row_height;
                bind(294,cy-row_height/2,popup.count>popup.visible()?346:356,row_height,pick,int(index));
                if(index==popup.cursor) paint.fill(294,cy-19,350,38,8,canvas::amber,.21f);
                if(index==popup.selected) paint.fill(304,cy-4,8,8,4,canvas::amber,1);
                value_label(popup.kind,index,cy,true);
            }
            if(popup.count>popup.visible()) {
                float offset=float(popup.first)/popup.count,size=float(popup.visible())/popup.count;
                // The thumb follows sub-row motion while the content advances in whole rows.
                if(mouse && mouse->drag && mouse->drag->item.op==scrollbar)
                    offset=mouse->fraction*(1-size);
                bind(640,anchor+6,16,extent,scrollbar,-1,offset,size);
                bool active=mouse && mouse->points_to(scrollbar);
                float bar=active?7.f:5.f;
                paint.fill(648-bar/2,anchor+6,bar,extent,bar/2,canvas::white,.15f);
                paint.fill(648-bar/2,anchor+6+extent*offset,bar,extent*size,bar/2,canvas::amber,active?1.f:.9f);
            }
            if(mouse) mouse->add(0,0,640,448,dismiss);
        }
    }
    unsigned end=unsigned(indices.size());
    if(!device_labels.empty()) {
        float x=paint.left,y=paint.top,scale=paint.scale;
        float stride=1.f/(state.outputs.size()+2);
        for(auto [index,cy]:device_labels)
            list.quad(width,height,x+322*scale,y+(cy-12)*scale,x+602*scale,y+(cy+12)*scale,
                      canvas::white,1,0,index*stride,1,(index+1)*stride);
        list.commands.insert(list.commands.begin(),command{0,0,width,height,end,
                             unsigned(indices.size())-end,-1,state.label_image});
    }
    list.commands.insert(list.commands.begin(),command{0,0,width,height,first,end-first});
    list.commands.insert(list.commands.begin(),command{0,0,width,height,0,0,glass});
}
}
