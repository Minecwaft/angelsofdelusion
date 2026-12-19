export module mojo.live:menu;
import std;
import hoshino;
import nangong;
#ifdef MOJO_GAMEPADS
import nangong.gameinput;
#endif
import rio;
import rio.windows;
import mojo.audio;
import mojo.save;
import mojo.checkpoint;
import mojo.audio_assets;
import mojo.assets;
import mojo.input;
import miyu;
import mojo.coop;
import mojo.stage;
import mojo.online;
import sunna;
import norma;
import aria;
import :audio;
import :input;

export namespace mojo::live {
enum class lobby {off,host,waiting,join,connecting,admitted,playing};
enum class choice {none,host,join,fresh,golf,copy,start,paste,retry,back,slot};
struct action {
    choice kind{};
    unsigned slot{};
    bool operator==(const action &) const=default;
    pc::target target() const noexcept {
        return kind==choice::slot?pc::target{pc::command::campaign_slot,int(slot)}:
            pc::target{pc::command::lobby_action,int(kind)};
    }
};
struct room_ui {
    lobby screen{};
    unsigned row{}; // Private pause menu only.
    action focus{},clicked{},selected{choice::fresh};
    online::status link{};
    bool owner{},starting{},retryable{};
    bool local_menu{};
    float copied{},phase{},tab{},admission{};
    std::array<float,unsigned(choice::slot)+save::slots+1> highlight{};
    bool browsing() const noexcept {return screen!=lobby::off && screen!=lobby::playing;}
    bool tabs() const noexcept {return screen==lobby::host || screen==lobby::join;}
    void show(lobby next) noexcept {
        screen=next;clicked=focus={};error={};copied=0;starting=false;
        highlight={};admission=0;
    }
    void status(online::status next) noexcept {
        if(owner && next!=link) {
            if(next==online::status::connected) focus={choice::start};
            if(next==online::status::waiting && link!=online::status::connected) focus={choice::copy};
        }
        link=next;
    }
    void copy_result(bool ok) noexcept {
        copied=ok?1.6f:0.f;error=ok?"":"Copy failed";
    }
    sim::phase overlay{};
    unsigned cursor{};
    void decorate(sim::World &w) const noexcept {
        if(w.flow!=sim::phase::playing || overlay==sim::phase::playing) return;
        w.flow=overlay;
        w.selection=w.goal.bonus_cursor=cursor;
    }
    std::string_view error{};
    bool online() const noexcept {return screen!=lobby::off;}
};
// PC deviation: display candidates remain separate until the first successful present and Keep.
using nangong::screen_size;
using display_catalog = nangong::display_catalog<save::display_options>;
using change = nangong::display_change;
// A popup has its own cursor. Browsing never applies intermediate caps,
// audio routes or GPU targets. Only the visible rows own pointer input.
using dropdown = miyu::dropdown<save::widget>;
struct option_state : nangong::display_confirm<save::display_options> {
    dropdown list{};
    bool hybrid_available{};
    void dismiss_list() noexcept {
        if(list) {list={};++revision;}
    }
    bool enabled(save::widget kind) const noexcept {
        return kind!=save::widget::resolution || pending.mode==save::window_mode::windowed;
    }
    dropdown choices(save::widget kind,unsigned value) const noexcept {
        using enum save::widget;
        if(!enabled(kind)) return {};
        return match(kind) -> dropdown {
        case mode => dropdown{kind,displays.sizes[1].empty()?1u:2u,value};
        case resolution => do {
            auto &sizes=displays.sizes[1];
            auto it=std::ranges::find(sizes,screen_size{pending.width,pending.height});
            do_return dropdown{kind,unsigned(sizes.size()),unsigned(it-sizes.begin())};
        };
        case rate => dropdown{kind,std::size(save::rates),unsigned(std::ranges::find(save::rates,value)-save::rates)};
        case endpoint => dropdown{kind,1+unsigned(outputs.size()),value};
        case antialiasing => dropdown{kind,unsigned(std::size(save::aa_names))-!hybrid_available,value};
        case toggle or slider or aspect => dropdown{};
        };
    }
    save::category tab{};
    display_catalog displays{};
    std::array<float,8> hot{};
    struct output {hoshino::hash128 key{};std::array<wchar_t,144> label{};};
    unsigned label_image{~0u};
    std::inplace_vector<output,32> outputs;
    bool devices(const rio::wasapi::endpoints &list) noexcept {
        const auto count=std::min<unsigned>(list.list.size(),outputs.capacity());
        auto name=[](const auto &entry) {
            return std::wstring_view(entry.name.data(),std::ranges::find(entry.name,L'\0')-entry.name.begin());
        };
        bool dirty=outputs.size()!=count;
        if(!dirty) for(unsigned i=0;i<count;++i) {
            if(outputs[i].key!=list.list[i].key ||
               !std::wstring_view(outputs[i].label.data()).ends_with(name(list.list[i]))) dirty=true;
        }
        if(!dirty) return false;
        outputs.clear();
        for(unsigned i=0;i<count;++i) {
            auto &source=list.list[i];
            auto &item=outputs.emplace_back();
            item.key=source.key;
            bool duplicate=false;
            for(unsigned j=0;j<count;++j)
                if(i!=j && source.name==list.list[j].name) duplicate=true;
            auto at=item.label.data();
            if(duplicate) {
                constexpr wchar_t hex[]=L"0123456789abcdef";
                for(int n=12;n>=0;n-=4) *at++=hex[(source.key.lo>>n)&15];
                *at++=L' ';
            }
            auto text=name(source);
            auto n=std::min(text.size(),item.label.size()-1-std::size_t(at-item.label.data()));
            *std::copy_n(text.data(),n,at)=L'\0';
        }
        label_image=~0u;
        if(tab==save::category::audio) {this->list={};++revision;}
        return true;
    }
    unsigned device_index(hoshino::hash128 key) const noexcept {
        if(key==hoshino::hash128{}) return 0;
        auto it=std::ranges::find(outputs,key,&output::key);
        return it==outputs.end()?unsigned(outputs.size())+1:unsigned(it-outputs.begin())+1;
    }
    void elapse(float dt,bool active,save::display_options confirmed) noexcept {
        if(expired(dt,active)) cancel(confirmed);
    }
    void cancel(save::display_options confirmed) noexcept {
        revert(confirmed);
        list={};
    }
};
struct menu {
    option_state settings{};
    float preview_delay{};
    bool publish_options{};
    void close_options() noexcept {
        settings.cancel(prefs.display());
        publish_options=true;visible=page::closed;
    }
    room_ui room{};
    page visible{};
    // PC deviation: lock input immediately, but keep the originating screen
    // until a slow file operation actually needs a wait indicator.
    page pending_from{};
    float wait_seconds{};
    page displayed() const noexcept {
        return visible==page::busy && wait_seconds<.25f?pending_from:visible;
    }
    bool show_lobby() const noexcept {
        return room.browsing() && !(visible==page::busy && op==save::action::scan && displayed()!=page::busy);
    }
    save::action op{};
    save::file_dates dates{};
    unsigned slot{}, first_slot{}, occupied{}, option{}, directions{};
    std::string_view notice{};
    save::preferences prefs{};
    save::campaign progress{1, 1};
    std::array<unsigned, save::slots + 1> stages{};
    bool load_stage{}, adjust_volume{}, opening_start{}, background_error{};
    // PC deviation: a mouse Quit requests confirmation before leaving Golf.
    bool golf_confirm{};
    // Co-op deviation: a transition can overtake a local file operation.
    // Drain its reply without reopening a stale save browser on another stage.
    bool discard_reply{};
    // A background write can still own the worker when a menu opens.
    // Preserve the original slot and payload until the worker accepts it.
    std::optional<save::request> deferred{},detached{};
    void dismiss_online() noexcept {
        if(visible==page::options) close_options();
        if(visible==page::busy) {
            if(deferred) {
                // A dismissed scan is obsolete. A confirmed write still owns
                // its original slot and settings even after the stage changes.
                if(deferred->op==save::action::write || deferred->op==save::action::settings)
                    detached=*deferred;
                deferred.reset();
            }
            else discard_reply=true;
        }
        visible=page::closed;
        room.overlay=sim::phase::playing;
        room.local_menu=false;
        directions=suppress_release=0;
    }
    unsigned suppress_release{};
    unsigned cue{};
    unsigned slot_count() const noexcept {
        return save::slots + (op == save::action::load && (occupied & (1u << save::slots)));
    }
    void restore(sim::World &w, const sim::board &board, const save::best_times &best) noexcept {
        save::restore(progress, w, board, best);
        load_stage = false;
    }
    void checkpoint(const sim::World &w) noexcept {
        progress = save::checkpoint(w);
    }
    void message(std::string_view text) noexcept {
        visible = page::notice;
        notice = text;
    }
    void request(auto &files, save::action action, bool replace = false) noexcept {
        if(detached && (action==save::action::write || action==save::action::settings))
            return message("BUSY");
        save::request job{action, action == save::action::scan || action == save::action::settings ? 0u : slot, progress, prefs, replace};
        if (detached || !files.submit(job)) deferred=job;
        pending_from=visible;
        wait_seconds=0;
        visible=page::busy;
    }
    void poll(auto &files) noexcept {
        if(detached && !discard_reply) {
            if(files.submit(*detached)) {
                detached.reset();
                discard_reply=true;
            }
            return;
        }
        if(deferred && !discard_reply) {
            if(files.submit(*deferred)) deferred.reset();
            return;
        }
        save::reply r{};
        if (!files.poll(r))
            return;
        if(std::exchange(discard_reply,false)) {
            if(r.error) background_error=true;
            return;
        }
        if (r.error) {
            message("FILE ERROR");
            return;
        }
        if (visible == page::busy && op == save::action::scan) {
            occupied = r.occupied;
            stages = r.stages;
            dates = r.dates;
            op = target;
            slot = first_slot = 0;
            visible = page::slots;
            return;
        }
        if (op == save::action::load) {
            if (!campaign::valid(r.progress.world, r.progress.stage)) {
                message("STAGE UNAVAILABLE");
                return;
            }
            slot = 0; // The load-only autosave row is never a destination for a later request.
            progress = r.progress;
            load_stage = true;
            visible = page::closed;
        } else if (op == save::action::settings)
            visible = page::closed;
        else if (op == save::action::erase)
            message("DELETED");
        else
            message("SAVED");
    }
    void pump(auto &files,background_saves &saves,float seconds=0) noexcept {
        preview_delay=std::max(0.f,preview_delay-seconds);
        if(std::exchange(publish_options,false) && (prefs!=saves.saved || saves.writing || saves.pending[saves.preferences]))
            saves.pending[saves.preferences]=save::request{save::action::settings,0,{},prefs};
        if(visible==page::busy) wait_seconds+=seconds;
        if(saves.publishing) {
            save::reply r{};
            if(!files.poll(r)) return;
            saves.publishing=false;
            if(saves.writing && !r.error) saves.saved=*saves.writing;
            saves.writing.reset();
            if(r.error) background_error=true;
        }
        poll(files);
        if(!deferred && !detached) saves.publish(files);
    }
    void open_options(bool held=false) noexcept {
        visible=page::options;option=0;opening_start=held;
        settings.list={};settings.tab={};settings.pending=prefs.display();settings.hot={};++settings.revision;
    }
    void category(unsigned index) noexcept {
        settings.list={};settings.tab=save::category(index%4);option=0;settings.hot={};++settings.revision;cue=cue::move;
    }
    const save::controls::page &controls(save::category tab) const noexcept {
        return save::controls::table.pages[room.local_menu][unsigned(tab)];
    }
    unsigned rows(save::category tab) const noexcept {return unsigned(controls(tab).size());}
    unsigned rows() const noexcept {return rows(settings.tab);}
    bool dirty_display() const noexcept {return settings.pending!=prefs.display();}
    unsigned actions() const noexcept {return rows()+1+unsigned(dirty_display());}
    void fields(auto visit) const noexcept {
        auto values=prefs;values.apply(settings.pending);
        auto &page=controls(settings.tab);
        for(unsigned row=0;row<page.size();++row)
            save::controls::dispatch(values,page[row],[&](const save::setting &field,auto value) {
                if constexpr(std::same_as<decltype(value),hoshino::hash128>)
                    visit(field,row,settings.device_index(value));
                else visit(field,row,unsigned(value));
            });
    }
    bool open_list() noexcept {
        auto &page=controls(settings.tab);
        if(option>=page.size()) return false;
        auto values=prefs;values.apply(settings.pending);
        save::controls::dispatch(values,page[option],[&](const save::setting &field,auto value) {
            if constexpr(std::same_as<decltype(value),hoshino::hash128>)
                settings.list=settings.choices(field.kind,settings.device_index(value));
            else settings.list=settings.choices(field.kind,unsigned(value));
        });
        auto &list=settings.list;
        if(!list) return false;
        list.center(list.selected<list.count?list.selected:0);
        ++settings.revision;
        return true;
    }
    void adjust(unsigned keys,float drag=-1) noexcept {
        if(keys&(pc::up|pc::down)) {
            unsigned count=actions();
            bool backward=keys&pc::up;
            auto &page=controls(settings.tab);
            auto next=option;
            do {
                if(backward?next==0:next+1>=count) return;
                next=backward?next-1:next+1;
            } while(next<page.size() && !settings.enabled(save::controls::table.entries[page[next]].kind));
            option=next;
            cue=cue::move;return;
        }
        if(!(keys&(pc::left|pc::right|pc::accept)) && drag<0) return;
        int step=(keys&pc::left)?-1:1;
        auto values=prefs;values.apply(settings.pending);
        auto &page=controls(settings.tab);
        if(option>=page.size()) return;
        save::controls::dispatch(values,page[option],[&](const save::setting &field,auto &value) {
            if(!settings.enabled(field.kind)) return;
            auto &list=settings.list;
            auto cycle=[&](unsigned i,unsigned count) {
                return list?list.cursor:(i+count+step)%count;
            };
            using T=std::remove_cvref_t<decltype(value)>;
            using enum save::widget;
            if constexpr(std::same_as<T,hoshino::hash128>) {
                auto count=unsigned(settings.outputs.size())+1;
                auto idx=cycle(std::min(settings.device_index(value),count-1),count);
                value=idx?settings.outputs[idx-1].key:hoshino::hash128{};
            } else {
                match(field.kind) {
                case mode or resolution => {
                    auto index=unsigned(values.mode);
                    if(field.kind==mode) {
                        auto target=cycle(index,2);
                        if(target==index) return;
                        index=target;
                    }
                    auto &sizes=settings.displays.sizes[index];
                    if(sizes.empty()) return;
                    auto it=std::ranges::find(sizes,screen_size{values.width,values.height});
                    unsigned i=unsigned(it-sizes.begin());
                    if(field.kind==mode) {
                        if(!index) i=unsigned(sizes.size())-1;
                        else if(it==sizes.end()) {
                            i=0;
                            for(unsigned j=0;j<sizes.size();++j)
                                if(sizes[j].w<=1280 && sizes[j].h<=720) i=j;
                        }
                    } else i=cycle(i,unsigned(sizes.size()));
                    values.mode=save::window_mode(index);
                    values.width=sizes[i].w;values.height=sizes[i].h;
                }
                case rate => {
                    auto i=std::ranges::find(save::rates,unsigned(value))-save::rates;
                    value=T(save::rates[cycle(unsigned(i),std::size(save::rates))]);
                }
                case slider => {
                    int n=drag>=0?int(std::round(std::lerp(float(field.low),float(field.high),drag))):int(value)+step;
                    value=T(std::clamp(n,int(field.low),int(field.high)));
                }
                case antialiasing => value=T(cycle(unsigned(value),unsigned(std::size(save::aa_names))-!settings.hybrid_available));
                case toggle or aspect => value=T(cycle(unsigned(value),field.high+1));
                case endpoint => {} // hash128 is handled above
                }
            }
        });
        bool changed=values.display()!=settings.pending;
        settings.pending=values.display();
        values.apply(prefs.display());
        if(values.music!=prefs.music || values.effects!=prefs.effects) {
            adjust_volume=true;
            if(preview_delay<=0) {cue=values.music!=prefs.music?cue::music_preview:cue::bump;preview_delay=.075f;}
        } else if(values!=prefs || changed) cue=cue::move;
        prefs=values;
    }
    save::action target{};
    input_packet filter(input_packet p, const sim::World &w, save::service &files) noexcept {
        constexpr unsigned cross = pad::cross, cancel = pad::circle, up = pad::up, right = pad::right, down = pad::down, left = pad::left;
        p.released &= ~suppress_release;
        suppress_release &= p.held;
        auto stick = sim::navigation(p);
        if (w.flow != sim::phase::playing || visible==page::options)
            p.pressed |= stick & ~directions & ~w.prior;
        directions = stick;
        auto keys = p.pressed;
        auto eat = [&] {
            p.pressed = p.released = 0;
            return p;
        };
        if(golf_confirm) {
            if(!campaign::golf(w.goal.stage) || !w.golf.paused) golf_confirm=false;
            else {
                if(keys&(cross|cancel)) {golf_confirm=false;cue=cue::confirm;}
                return keys&cross?input_packet{.pressed=cancel}:input_packet{};
            }
        }
        match (visible) {
            case page::closed => {
                if (w.flow == sim::phase::title && w.mods.elapsed) return eat();
                // A background failure must not steal gameplay input or replace a dialog.
                if (background_error && (w.flow == sim::phase::paused || w.flow == sim::phase::title)) {
                    background_error = false;
                    message("SAVE FAILED");
                    return eat();
                }
                // Co-op deviation: divert the added carousel entry to Host or Join.
                if (w.flow==sim::phase::title && w.selection==1 && (keys&(cross|8))) {
                    room.show(lobby::host);
                    stages={};occupied=0;
                    target=save::action::load;op=save::action::scan;
                    request(files,op);
                    cue=cue::confirm;
                    return {};
                }
                if (w.flow == sim::phase::title && (keys & (cross | 8)) && (w.selection==2 || w.selection==3)) {
                    cue = cue::confirm; // TitleScreenControls confirms LOAD GAME and OPTIONS as it does SINGLE PLAYER.
                    if (w.selection == 2) {
                        target = save::action::load;
                        op = save::action::scan;
                        request(files, op);
                    } else {
                        open_options((p.held&pad::start)!=0);
                    }
                    return eat();
                }
                if (room.online() && !room.owner) return p;
                const unsigned selected=p.direct && p.direct<=pause_menu::count?p.direct-1u:w.selection;
                if (w.flow != sim::phase::paused || p.released != cross || !selected || selected >= 5)
                    return p;
                cue = cue::confirm; // CheckPauseMenuController confirms every entry with 3548.
                // Co-op deviation: changing or deleting the campaign requires leaving.
                if (room.online() && (selected==1 || selected==3 ||
                    (campaign::golf(w.goal.stage) && selected==2))) return {};
                if (selected <= 3) {
                    // SaveOyGameFile stores current stage, energy spent, turbo and earned bonus infusers.
                    checkpoint(w);
                    target = selected == 1   ? save::action::load
                             : selected == 2 ? save::action::write
                                                : save::action::erase;
                    op = save::action::scan;
                    request(files, op);
                } else {
                    open_options();
                }
            }
            case page::busy => {}
            case page::notice => {
                // OnConfirmSuccess and the OnConfirmError callbacks play 3548 when dismissed.
                if (keys & (cross | cancel)) {
                    visible = page::closed;
                    cue = cue::confirm;
                }
            }
            case page::options => {
                bool back=(keys&(cancel|pad::triangle)) || ((p.released&pad::start) && !opening_start);
                opening_start &= (p.held&pad::start)!=0;
                if(settings.transition==change::confirm) {
                    if(keys&pad::dpad) option^=1;
                    if(back || ((keys&cross) && option)) settings.cancel(prefs.display());
                    else if(keys&cross) {
                        prefs.apply(settings.pending);settings.transition=change::none;
                        publish_options=true;++settings.revision;option=0;
                    }
                } else if(settings.transition==change::none) {
                    auto &list=settings.list;
                    if(list) {
                        if(back) settings.dismiss_list();
                        else if(keys&(pc::zoom_in|pc::zoom_out))
                            category(unsigned(settings.tab)+(keys&pc::zoom_in?3:1));
                        else if(keys&cross) {
                            adjust(pc::accept);
                            settings.dismiss_list();
                        } else if(keys&(up|down|left|right)) {
                            if(list.move(keys&(up|left))) cue=cue::move;
                        }
                    } else if(back || ((keys&cross) && option==rows())) {
                        suppress_release=p.held&(cross|pad::triangle|pad::start|cancel);
                        close_options();
                    } else if((keys&cross) && option>rows() && dirty_display()) {
                        settings.transition=change::apply;++settings.revision;option=0;
                    } else if(keys&(pc::zoom_in|pc::zoom_out))
                        category(unsigned(settings.tab)+(keys&pc::zoom_in?3:1));
                    else if(keys&(cross|left|right) && open_list()) {
                        if(!(keys&cross)) list.move(keys&left);
                    } else adjust(keys);
                }
                return {};
            }
            case page::confirm => {
                if (keys & cancel) { visible = page::slots; return eat(); }
                // OnConfirmSave, OnConfirmLoad and OnConfirmDelete.
                if (keys & cross) {
                    cue = cue::confirm;
                    request(files, op, true);
                }
            }
            case page::slots => {
                if (keys & cancel) { visible = page::closed; return eat(); }
                // Save/Load/DeleteGameOverlayControls: 3547 for each move and 3548 for a choice.
                if (keys & (up | down))
                    cue = cue::move;
                if (keys & up)
                    slot = (slot + slot_count() - 1) % slot_count();
                if (keys & down)
                    slot = (slot + 1) % slot_count();
                // PC deviation: moving from Auto to another visible row must
                // leave that row under the pointer until the click completes.
                if(slot<first_slot) first_slot=slot;
                if(slot>=first_slot+save::slots) first_slot=slot+1-save::slots;
                if (keys & cross) {
                    cue = cue::confirm;
                    bool filled = occupied & (1u << slot);
                    if (!filled && op != save::action::write)
                        message("EMPTY");
                    else if (filled && op != save::action::load)
                        visible = page::confirm;
                    else
                        request(files, op);
                }
            }
        }
        return eat();
    }
};

// Co-op deviation: presentation, pointer hit testing and navigation use the same controls.
struct lobby_layout {
    struct control {action id;float x,y,w,h;bool enabled;};
    std::inplace_vector<control,save::slots+10> items;
    float height{},error_y{},saves_y{};
    // Measuring a tab includes its optional error and retry rows.
    explicit lobby_layout(const menu &m,std::optional<lobby> measure={}) noexcept {
        auto &r=m.room;
        auto screen=measure.value_or(r.screen);
        bool error_visible=measure || !r.error.empty();
        bool ready=m.visible!=page::busy && !r.starting;
        static constexpr float gap=10,button=56,slot=44,heading=46,error=38;
        float y=30;
        auto add=[&](action id,bool enabled=true,float h=button) {
            items.unchecked_push_back({id,32,y,448,h,ready && enabled});
            y+=h+gap;
        };
        if(screen==lobby::host || screen==lobby::join) {
            items.unchecked_push_back({{choice::host},32,y,224,48,ready});
            items.unchecked_push_back({{choice::join},256,y,224,48,ready});
            y+=76;
        } else y+=148;
        if(screen==lobby::host) {
            add({choice::fresh});
            add({choice::golf});
            if(m.occupied) {
                saves_y=y+heading/2;y+=heading;
                for(unsigned n=0;n<=save::slots;++n) {
                    unsigned i=n?n-1:save::slots;
                    if(m.occupied&(1u<<i)) add({choice::slot,i},m.stages[i]!=0,slot);
                }
            }
        } else if(screen==lobby::waiting) {
            if(r.link==online::status::failed) add({choice::retry});
            else {
                add({choice::copy},r.link==online::status::waiting || r.link==online::status::connected);
                add({choice::start},r.link==online::status::connected);
            }
        } else if(screen==lobby::join) {
            if(measure || (r.retryable && error_visible)) add({choice::retry});
            add({choice::paste});
        }
        if(error_visible) {error_y=y+error/2;y+=error;}
        y+=4;
        add({choice::back},true,42);
        height=y+12;
    }
    bool enabled(action id) const noexcept {
        for(auto &c:items) if(c.id==id) return c.enabled;
        return false;
    }
    action navigate(action from,int step=0) const noexcept {
        int count=int(items.size()),at=-1;
        for(int i=0;i<count;++i) if(items[i].id==from && items[i].enabled) at=i;
        if(at>=0 && !step) return from;
        if(at<0 && step<0) at=0;
        if(!step) step=1;
        for(int i=0;i<count;++i) {
            at=(at+step+count)%count;
            auto &c=items[at];
            if(c.enabled && c.id.kind!=choice::host && c.id.kind!=choice::join) return c.id;
        }
        return {};
    }
};
inline context bindings(const sim::World &w,const menu &ui) noexcept {
    using enum sim::phase;
    if(ui.golf_confirm) return context::menu;
    if(ui.visible!=page::closed || ui.room.local_menu ||
       (ui.room.online() && ui.room.screen!=lobby::playing)) return context::menu;
    return match(w.flow) -> context {
    case paused => context::pause;
    case confirm => context::retry;
    case infuser_select => context::infuser;
    case ball_select => context::ball;
    case golf_card or golf_finish => context::card;
    case playing => do {
        if(!campaign::golf(w.goal.stage)) do_return context::play;
        if(w.mods.elapsed && !w.skip_help) do_return context::dialogue;
        if(w.golf.paused) do_return context::golf_pause;
        if(w.golf.notice) do_return context::dialogue;
        do_return w.golf.placed&(1u<<w.golf.player)?context::swing:context::tee;
    };
    case title or quitting or golf_setup => context::menu;
    case complete or advance or quit or closing or retry_close or retry_open or opening or
         world_in or world_hold or world_out or world_skip or stage_in or stage_hold or approach or
         help or game_over or world_complete or game_complete => context::dialogue;
    };
}
inline unsigned page_id(const sim::World &w,const menu &ui) noexcept {
    // Only a change of card invalidates input. Cursor movement stays on-page.
    bool second=(w.flow==sim::phase::world_complete && w.mods.elapsed>=200) ||
                (w.flow==sim::phase::golf_finish && w.selection!=0);
    static_assert(campaign::boards<=128);
    if(ui.visible==page::options) return 0x80000000u|ui.settings.revision;
    return 1+unsigned(w.flow)+(unsigned(ui.visible)<<6)+(unsigned(ui.room.screen)<<10)+
        (unsigned(ui.room.local_menu)<<14)+(unsigned(bindings(w,ui))<<15)+(unsigned(w.goal.stage)<<20)+(unsigned(w.golf.player)<<28)+(unsigned(second)<<27);
}
inline void begin_layout(pc::interface &layout,const sim::World &w,const menu &ui,
                         float width,float height,float horizontal,float vertical) noexcept {
    if(ui.room.browsing() || ui.visible==page::options) {
        layout.begin(page_id(w,ui),width,height,1,1);
        return;
    }
    layout.begin(page_id(w,ui),width,height,horizontal,vertical);
    // PC deviation: every dialogue click sends Enter. Only the simulation
    // decides when a timed card or its reward can advance.
    if(bindings(w,ui)==context::dialogue)
        layout.add(320.f-320.f/horizontal,224.f-224.f/vertical,640.f/horizontal,448.f/vertical);
}
inline bool can_capture(const sim::World &w,const menu &ui) noexcept {
    return pc::playing(bindings(w,ui)) && !w.traveling() && !w.respawn && !w.diode_phase;
}
// PC deviation: orbit the exact interpolated marble drawn this frame.
// TrackBall's delayed target remains authoritative for pad play and scripted shots.
inline sim::point orbit_target(const sim::World &w,sim::point center,sim::point follow,bool pc) noexcept {
    using enum sim::phase;
    if(!pc || w.traveling() || w.hidden() || w.respawn) return follow;
    return w.flow==playing || w.flow==paused || w.flow==confirm || w.flow==quitting ||
           w.flow==ball_select || w.flow==infuser_select || w.flow==golf_card ? center : follow;
}
// Apply one tick of mouse motion to both interpolation endpoints. Remaining
// stick motion interpolates normally. Previewing never commits the raw queue.
inline void display_camera(sim::World &previous,sim::World &current,input_packet consumed,input_packet pending) noexcept {
    sim::mouse_camera(previous,consumed);
    sim::mouse_camera(previous,pending);
    sim::mouse_camera(current,pending);
}
inline input_packet sample(input &in,input_gate &gate,menu &ui,const sim::World &w,
                           std::uint64_t until,bool debug) noexcept {
    using enum pc::command;
    if(debug || !in.focus || in.minimized) ui.settings.dismiss_list();
    auto screen=page_id(w,ui);
    auto mode=bindings(w,ui);
    if(screen!=in.screen || debug!=gate.captured) {
        in.blocked_keys=in.held;
        in.recenter=in.deflected;
        in.last_tick={};
        in.buttons=0;in.scrolling=0;in.right_down=false;
        if(in.charging) {in.reset_charge=true;in.charging=false;}
        if(in.layout.page!=screen || debug) in.layout.cancel_press();
        in.screen=screen;
        in.mode=mode;
        gate.blocked|=gate.physical;
    }
    auto physical=in.collect(until,gate.physical,ui.prefs);
    auto p=gate.route(physical,{w.flow,ui.visible},debug);
    if(debug || !in.focus || in.minimized) {
        in.last_tick={};
        return {.cancel_swing=physical.cancel_swing};
    }
    if(pc::playing(mode)) {
        if(!can_capture(w,ui)) {
            p.look_x=p.look_y=p.wheel=0;
            in.buttons=0;
        }
        if(mode==context::swing && w.golf.moving) in.charging=false;
        in.last_tick=p;
        return p;
    }
    bool horizontal=mode==context::ball || mode==context::tee || mode==context::card ||
        (ui.visible==page::closed && !ui.room.online() &&
         (w.flow==sim::phase::title || w.flow==sim::phase::golf_setup));
    if(in.layout.drag || in.layout.changed) in.scrolling=0;
    if(std::abs(in.scrolling)>=120) {
        bool forward=in.scrolling<0;
        in.scrolling+=forward?120:-120;
        if(ui.settings.list) p.pressed|=forward?pc::down:pc::up;
        else if(ui.visible==page::options) p.pressed|=forward?pc::left:pc::right;
        else p.pressed|=horizontal?(forward?pc::right:pc::left):(forward?pc::down:pc::up);
        in.layout.cancel_press();
    }
    if(in.layout.page!=screen) return p;
    if(case {auto changed}=in.layout.changed && ui.visible==page::options) {
        in.layout.changed.reset();
        if(changed.op==scrollbar) {
            if(ui.settings.list) ui.settings.list.scroll(in.layout.fraction);
        } else {
            ui.option=unsigned(changed.row);
            ui.adjust(0,in.layout.fraction);
        }
        return {};
    }
    auto clicked=in.layout.take(until,hoshino::clock::qpc_frequency());
    auto item=clicked?clicked:std::exchange(in.layout.hover,{});
    if(!item) return p;
    in.layout.hover.reset();
    if(ui.room.browsing()) {
        if(item->op!=lobby_action && item->op!=campaign_slot) return p;
        action a=item->op==campaign_slot?action{choice::slot,unsigned(item->row)}:action{choice(item->row)};
        if(clicked) ui.room.clicked=a;
        else if(a!=ui.room.focus) ui.cue=cue::move;
        return p;
    }
    if(ui.visible==page::options && ui.settings.list) {
        auto &list=ui.settings.list;
        if(item->op==pick && unsigned(item->row)-list.first<list.visible()) {
            list.focus(unsigned(item->row));
            if(clicked) p.pressed|=pc::accept;
        } else if(clicked) p.pressed|=pc::cancel(mode);
        return p;
    }
    if(item->op==tab && ui.visible==page::options) {
        if(clicked) ui.category(unsigned(item->row));
        return {};
    }
    if(item->row>=0) {
        unsigned row=item->row;
        if(ui.visible==page::slots && row<ui.slot_count()) {
            if(ui.slot!=row) ui.cue=cue::move;
            ui.slot=row;
        } else if(ui.visible==page::options) {
            if(ui.option!=row) ui.cue=cue::move;
            ui.option=row;
        } else if(ui.room.local_menu) {
            if(ui.room.row!=row) ui.cue=cue::move;
            ui.room.row=row;
        } else if(mode==context::pause) p.direct=static_cast<unsigned char>(row+1);
        else if(mode==context::infuser) p.direct=static_cast<unsigned char>(row+9);
    }
    if(clicked) {
        if(item->op==quit && mode==context::golf_pause) {
            ui.golf_confirm=true;
            ui.cue=cue::confirm;
            return {};
        }
        unsigned button=item->op==previous?pc::left:item->op==next || item->op==adjust?pc::right:
                item->op==dismiss?pc::cancel(mode):item->op==card?pc::scorecard:
                pc::accept;
        // The paused scorecard control resumes before opening the card.
        if(item->op==card && mode==context::golf_pause) button|=pc::pause;
        p.pressed|=button;p.released|=button;
    }
    return p;
}

}
