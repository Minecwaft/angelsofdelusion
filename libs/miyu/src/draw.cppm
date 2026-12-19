export module miyu:draw;
import std;
import hoshino;
import aria;
import nangong;
export import miyu.modes;
import :glass;

export namespace miyu {
template<class Mode> struct [[=hoshino::packed{96, 8}]] push_constants {
    std::uint64_t address;
    unsigned image, sampler;
    std::array<float, 4> model, eye;
    std::array<float, 2> projection;
    Mode hud{};
    unsigned reserved{};
    std::array<float, 4> modulation{}, roll{};
};
using overlay_constants = push_constants<overlay_mode>;
// A smoothstep easing of a hover or focus fraction toward on/off over 0.16 s.
inline float smooth_approach(float &v,bool on,float dt) noexcept {
    v=std::clamp(v+(on?dt:-dt)/.16f,0.f,1.f);
    return v*v*(3-2*v);
}
struct glyph {float advance,x,y,right,bottom,u,v,u1,v1;};
struct face {float size{},ascent{},descent{};std::array<glyph,128> chars{};};
// Native-size strikes, so small labels get real coverage instead of a minified large face.
struct typeface {
    static constexpr std::array sizes{12,14,16,18,20,23,26,31,38,48};
    std::array<face,sizes.size()> strikes{};
    const face &nearest(float pixels) const noexcept {
        unsigned i=0;
        while(i+1<sizes.size() && pixels*2>=sizes[i]+sizes[i+1]) ++i;
        return strikes[i];
    }
};
struct draw_list {
    // Keep the fixed staging buffers off the main thread's stack.
    struct mesh_storage {
        std::inplace_vector<vertex, 32768> vertices;
        std::inplace_vector<unsigned, 98304> indices;
    };
    std::unique_ptr<mesh_storage> storage = std::make_unique<mesh_storage>();
    std::inplace_vector<command, 128> commands;
    panel_list panels;

    typeface regular{},heading{};
    float white_u{},white_v{};
    bool visible() const noexcept { return !commands.empty(); }
    auto windows() const { return std::span<const panel>(panels); }
    auto mesh() const { return std::span<const vertex>(storage->vertices); }
    auto batches() const { return std::span(commands); }
    hoshino::result<void> atlas(unsigned &width,unsigned &height,std::vector<std::byte> &pixels) {
        using nangong::glyph_metrics;
        constexpr unsigned count=95,cell=64;
        std::array<wchar_t,count> chars{};
        std::array<std::wstring_view,count> names{};
        for(unsigned i=0;i<count;++i) {chars[i]=wchar_t(32+i);names[i]={&chars[i],1};}
        constexpr unsigned factor=2,large=cell*factor;
        std::vector<std::byte> coverage(large*large*count*4),strip(cell*cell*count*4);
        width=2048;height=1536;
        pixels.assign(width*height*4,std::byte{255});
        for(unsigned i=3;i<pixels.size();i+=4) pixels[i]={};
        pixels[3]=std::byte{255};white_u=.5f/width;white_v=.5f/height;
        unsigned x=3,y=2,next=y;
        for(bool bold:{false,true}) for(unsigned j=0;j<typeface::sizes.size();++j) {
            std::array<int,count> advances{};
            glyph_metrics metrics{int(typeface::sizes[j]*factor),bold,advances};
            nangong::label_atlas(names,large,large,coverage,&metrics)??;
            // Box filter at bake time. GDI can return aliased strikes on a
            // desktop where system text smoothing is disabled.
            for(unsigned k=0;k<cell*cell*count;++k) {
                auto src=coverage.data()+((k/cell)*large+k%cell)*factor*4;
                auto a=[&](unsigned n) {return std::to_integer<unsigned>(src[4*n+3]);};
                auto out=strip.data()+k*4;
                out[0]=out[1]=out[2]=std::byte{255};
                out[3]=std::byte((a(0)+a(1)+a(large)+a(large+1)+2)/4);
            }
            auto &font=(bold?heading:regular).strikes[j];
            font.size=float(typeface::sizes[j]);font.ascent=float(metrics.ascent)/factor;font.descent=-float(metrics.descent)/factor;
            for(unsigned i=0;i<count;++i) {
                auto &g=font.chars[32+i];
                g.advance=float(advances[i])/factor;
                if(!i) continue;
                unsigned l=cell,t=cell,r=0,b=0;
                auto row=[&](unsigned line) {return strip.data()+(i*cell+line)*cell*4;};
                for(unsigned line=0;line<cell;++line) for(unsigned col=0;col<cell;++col)
                    if(row(line)[4*col+3]!=std::byte{}) {
                        l=std::min(l,col);t=std::min(t,line);r=std::max(r,col+1);b=std::max(b,line+1);
                    }
                if(!r) return std::unexpected(std::make_error_code(std::errc::invalid_argument));
                if(x+r-l>=width) {x=2;y=next;}
                if(y+b-t>=height) return std::unexpected(std::make_error_code(std::errc::no_buffer_space));
                for(unsigned line=t;line<b;++line)
                    std::memcpy(pixels.data()+((y+line-t)*width+x)*4,row(line)+l*4,(r-l)*4);
                g.x=float(l)-metrics.inset/factor;g.right=float(r)-metrics.inset/factor;g.y=float(t);g.bottom=float(b);
                g.u=float(x)/width;g.v=float(y);g.u1=float(x+r-l)/width;g.v1=float(y+b-t);
                x+=r-l+2;next=std::max(next,y+b-t+2);
            }
        }
        height=next;
        pixels.resize(width*height*4);
        white_v=.5f/height;
        for(auto *family:{&regular,&heading}) for(auto &font:family->strikes) for(auto &g:font.chars) {
            g.v/=height;g.v1/=height;
        }
        return {};
    }
    struct text_bounds {
        float advance{},left{},right{},top{},bottom{},baseline{},descent{};
    };
    static const glyph &character(const face &font,char ch) noexcept {
        return font.chars[ch>=32 && ch<127?unsigned(ch):63u];
    }
    static text_bounds measure(const face &font,std::string_view text) noexcept {
        text_bounds box{};
        box.baseline=font.ascent;box.descent=font.descent;
        bool first=true;
        for(char ch:text) {
            auto &g=character(font,ch);
            if(ch!=' ') {
                float l=box.advance+g.x,r=box.advance+g.right;
                box.left=first?l:std::min(box.left,l);box.right=first?r:std::max(box.right,r);
                box.top=first?g.y:std::min(box.top,g.y);box.bottom=first?g.bottom:std::max(box.bottom,g.bottom);
                first=false;
            }
            box.advance+=g.advance;
        }
        return box;
    }
    // Glass reads only what lies behind the windows.
    [[=hoshino::hot]] aria::result<void> record(aria::recorder &cmd, aria::image_handle target, const backdrop *glass,
                              aria::pipeline_handle overlay, overlay_constants pc) const {
        if (commands.empty())
            return {};
        auto bytes = std::as_bytes(std::span(storage->vertices));
        auto indices = std::as_bytes(std::span(storage->indices));
        auto slice = cmd.allocate(std::max<std::size_t>(bytes.size() + indices.size(), 64), 64)??;
        std::memcpy(slice.bytes.data(), bytes.data(), bytes.size());
        std::memcpy(slice.bytes.data() + bytes.size(), indices.data(), indices.size());
        auto regions = glass ? blur_regions(panels, glass->width, glass->height) : blur_plan{};
        if(regions.empty()) glass=nullptr;
        if (glass) {
            std::inplace_vector<aria::image_copy,panel_list::capacity()> copies;
            for(auto &area:regions) {
                auto r=area.copy;
                copies.unchecked_push_back({r.x0,r.y0,r.x1-r.x0,r.y1-r.y0,r.x0,r.y0});
            }
            if(!cmd.copy(target,glass->raw,copies)) glass=nullptr;
        }
        if (glass) {
            cmd.sample(glass->raw)??;
            for(unsigned i=0;i<std::size(levels);++i) {
                const auto &into=glass->blur[levels[i]];
                cmd.begin_rendering(into,{0,0,0,1})??;
                cmd.bind(glass->pipeline)??;
                overlay_constants p=pc;
                p.hud=decltype(p.hud)(overlay_mode::blur);
                p.image=i?glass->blur_slot[levels[i-1]]:glass->raw_slot;
                auto step=[&](unsigned n) {return (i<3?1.f:1.5f)/(i?extent(n,levels[i-1]):n);};
                p.eye={step(glass->width),step(glass->height),i<3?0.f:1.f,0};
                cmd.push(p);
                for(auto &area:regions) {
                    auto r=area.passes[i];
                    cmd.set_scissor(int(r.x0),int(r.y0),r.x1-r.x0,r.y1-r.y0)??;
                    cmd.draw(3);
                }
                cmd.end_rendering();
                cmd.sample(into)??;
            }
        }
        cmd.begin_rendering(target, std::nullopt)??;
        cmd.bind(overlay)??;
        overlay_constants widgets = pc;
        widgets.address = slice.address;
        widgets.hud = decltype(widgets.hud)(overlay_mode::widgets);
        widgets.reserved = unsigned(bytes.size() / sizeof(unsigned)); // first index in 32-bit words
        bool widgets_bound = false;
        for (auto batch : commands) {
            cmd.set_scissor(batch.x, batch.y, batch.width, batch.height)??;
            if (batch.panel >= 0) {
                if (!glass)
                    continue;
                auto &g = panels[unsigned(batch.panel)];
                overlay_constants p = pc;
                p.hud = decltype(p.hud)(overlay_mode::glass);
                p.image = glass->raw_slot;
                p.reserved = glass->blur_slot[0];
                p.model = {g.x, g.y, g.width, g.height};
                p.eye = {float(glass->width), float(glass->height), g.radius, g.alpha};
                p.projection = {1, 36};                  // fully frosted; 36 px shadow margin
                p.modulation = {.07f, .08f, .11f, .42f}; // a dark tint keeps white text legible
                p.roll = {-46, 18, .6f, 1.45f};          // refraction, bevel, dispersion, vibrancy
                cmd.bind(glass->pipeline)??;
                cmd.push(p);
                cmd.draw(6);
                cmd.bind(overlay)??;
                widgets_bound = false;
                continue;
            }
            auto image=batch.image==~0u?pc.image:batch.image;
            if (!widgets_bound || widgets.image!=image) {
                widgets.image=image;
                cmd.push(widgets);
                widgets_bound = true;
            }
            cmd.draw(batch.count, 1, batch.first);
        }
        cmd.end_rendering();
        return {};
    }

    [[=hoshino::hot]] void quad(float w,float h,float x,float y,float x1,float y1,unsigned rgb,float alpha,
              float u,float v,float u1,float v1) noexcept
        pre<audit>(w>0 && h>0 && storage && storage->vertices.capacity()-storage->vertices.size()>=4 &&
            storage->indices.capacity()-storage->indices.size()>=6) {
        auto &[vertices,indices]=*storage;
        unsigned base=unsigned(vertices.size());
        auto point=[&](float px,float py,float a,float b) {
            vertices.unchecked_push_back({2*px/w-1,2*py/h-1,alpha,float(rgb>>16)/255,
                float((rgb>>8)&255)/255,float(rgb&255)/255,a,b});
        };
        point(x,y,u,v);point(x1,y,u1,v);point(x1,y1,u1,v1);point(x,y1,u,v1);
        for(unsigned i:{0,1,2,0,2,3}) indices.unchecked_push_back(base+i);
    }
    // Inner and outer contours give a one-pixel antialiased edge at any DPI.
    [[=hoshino::hot]] void rounded(float w,float h,float x,float y,float width,float height,float radius,
                 unsigned rgb,float alpha) noexcept
        pre<audit>(w>0 && h>0 && storage && storage->vertices.capacity()-storage->vertices.size()>=73 &&
            storage->indices.capacity()-storage->indices.size()>=324) {
        radius=std::min({radius,width*.5f,height*.5f});
        auto &[v,i]=*storage;
        unsigned first=unsigned(v.size());
        auto point=[&](float px,float py,float opacity) {
            v.unchecked_push_back({2*px/w-1,2*py/h-1,opacity,float(rgb>>16)/255,
                float((rgb>>8)&255)/255,float(rgb&255)/255,white_u,white_v});
        };
        point(x+width/2,y+height/2,alpha);
        constexpr unsigned samples=9,count=samples*4;
        static constexpr auto corner_dirs = [] consteval {
            constexpr unsigned samples = 9, count = samples * 4;
            std::array<std::pair<float, float>, count> out{};
            for (unsigned j = 0; j < count; ++j) {
                const auto c = j / samples;
                const float a = (c + float(j % samples) / (samples - 1)) * std::numbers::pi_v<float> / 2.f;
                out[j] = {std::cos(a), std::sin(a)};
            }
            return out;
        }();
        for(unsigned j=0;j<count;++j) {
            auto c=j/samples;
            auto [dx,dy]=corner_dirs[j];
            float cx=x+(c==1 || c==2?radius:width-radius),cy=y+(c<2?height-radius:radius);
            for(float delta:{-.5f,.5f}) {
                float r=std::max(0.f,radius+delta);
                point(cx+r*dx,cy+r*dy,delta<0?alpha:0.f);
            }
            unsigned b=first+1+2*j,n=first+1+2*((j+1)%count);
            for(unsigned index:{first,b,n,b,b+1,n,n,b+1,n+1}) i.unchecked_push_back(index);
        }
    }
};

inline bool draw_guard(const draw_list &list, unsigned commands) noexcept {
    const auto &[vertices, indices] = *list.storage;
    return list.panels.size() < list.panels.capacity() &&
           commands <= list.commands.capacity() - list.commands.size() &&
           vertices.capacity() - vertices.size() >= 8192 &&
           indices.capacity() - indices.size() >= 24576;
}
// All coordinates are in panel units. Snap the translated ink box once per run.
struct canvas {
    draw_list &list;
    float width,height,left,top,scale;
    // Fit the entire tab group once. The current page controls only the glass extent.
    static canvas glass(draw_list &list,float width,float height,float w,float h,
                        std::initializer_list<float> tab_heights={}) noexcept {
        float frame=h;
        for(float page:tab_heights) frame=std::max(frame,page);
        float s=std::min({width/(w+40),height/(frame+40),std::max(.78f,height/1080.f)});
        float x=std::round((width-w*s)*.5f),y=std::round((height-frame*s)*.5f);
        list.panels.unchecked_push_back({nullptr,x,y,w*s,h*s,26*s,1});
        canvas paint{list,width,height,x,y,s};
        paint.fill(0,0,w,h,26,0x101116,.76f);
        return paint;
    }
    // Register a hit region in the pointer map's logical canvas.
    template<class Map>
    void bind(Map &mouse,float x,float y,float w,float h,typename Map::command_type op,int row,
              float offset=0,float size=0) const noexcept {
        mouse.add((left+x*scale)*Map::width/width,(top+y*scale)*Map::height/height,
                  w*scale*Map::width/width,h*scale*Map::height/height,op,row,false,offset,size);
    }
    void fill(float x,float y,float w,float h,float radius,unsigned color,float alpha) const noexcept {
        list.rounded(width,height,left+x*scale,top+y*scale,w*scale,h*scale,radius*scale,color,alpha);
    }
    static constexpr unsigned white=0xfffaf2,amber=0xffbf58,muted=0xbfc1c9,ink=0x171619;
    void button(float x,float y,float w,float h,float hot,bool primary,bool focused,
                bool hover,bool pressed,float alpha=1) const noexcept {
        if(focused || hover) fill(x-2,y-2,w+4,h+4,14,hover?white:amber,.45f+.45f*hot);
        fill(x,y,w,h,12,ink,focused || hover?1:.4f);
        fill(x,y,w,h,12,primary?amber:white,primary?(pressed?.68f:.90f+.1f*hot)*alpha:
             pressed?.24f:.055f+.1f*hot);
    }
    void toggle(float x,float cy,bool on) const noexcept {
        fill(x,cy-14,54,28,14,on?amber:muted,on?1:.35f);
        fill(x+(on?29:3),cy-11,22,22,11,on?ink:white,1);
    }
    void slider(float x,float cy,float w,float fraction) const noexcept {
        fill(x,cy-3,w,6,3,white,.22f);
        if(fraction>0) fill(x,cy-3,w*fraction,6,3,amber,1);
        fill(x+w*fraction-10,cy-10,20,20,10,white,1);
    }
    void label(std::string_view text,float x,float y,float size,unsigned color,
               float opacity=1,int align=0,bool bold=false,bool baseline=false) const noexcept {
        float pixels=size*scale;
        auto &font=(bold?list.heading:list.regular).nearest(pixels);
        if(std::abs(font.size-pixels)<=1.25f) pixels=font.size;
        float k=pixels/font.size;
        auto box=list.measure(font,text);
        float dx=std::lerp(box.left,box.right,(align+1)*.5f);
        // Columns share the row's cap line regardless of descenders in individual words.
        auto &cap=list.character(font,'H');
        float dy=baseline?(cap.y+cap.bottom)*.5f:(box.top+box.bottom)*.5f;
        float px=std::round(left+x*scale-dx*k),py=std::round(top+y*scale-dy*k);
        for(char c:text) {
            auto &g=list.character(font,c);
            if(c!=' ') list.quad(width,height,px+g.x*k,py+g.y*k,px+g.right*k,py+g.bottom*k,
                                 color,opacity,g.u,g.v,g.u1,g.v1);
            px+=g.advance*k;
        }
    }
    void column(std::string_view text,float x,float y,float size,unsigned color,
                float opacity=1,int align=1,bool bold=false) const noexcept {
        label(text,x,y,size,color,opacity,align,bold,true);
    }
    void dropdown(float x,float cy,float w,bool expanded,bool enabled) const noexcept {
        fill(x,cy-21,w,42,10,ink,enabled?.62f:.24f);
        // Rotate the same glyph as the directional selector around its ink center.
        auto first=list.storage->vertices.size();
        float cx=x+w-24;
        label(">",cx,cy,23,enabled?amber:muted,enabled?1:.45f,0,true);
        float ox=2*(left+cx*scale)/width-1,oy=2*(top+cy*scale)/height-1;
        for(auto &v:std::span(list.storage->vertices).subspan(first)) {
            float dx=(v.x-ox)*width,dy=(v.y-oy)*height;
            v.x=ox+(expanded?dy:-dy)/width;
            v.y=oy+(expanded?-dx:dx)/height;
        }
    }
    void selector(float center,float y,float span) const noexcept {
        label("<",center-span*.5f,y,24,amber,1,0,true);
        label(">",center+span*.5f,y,24,amber,1,0,true);
    }
    void tab(std::string_view name,float cx,float cy,float size,bool active,bool hovered) const noexcept {
        label(name,cx,cy,size,active?amber:hovered?white:muted,1,0,true);
    }
};
}
