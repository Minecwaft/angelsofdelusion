module;
#include <windows.h>
#include <windowsx.h>
#include <imm.h>
export module nangong:window;
import std;
import std.effects.win32;
import hoshino;
import :events;
import :display;

import :native;

export namespace nangong {
// Borderless keeps the desktop mode. Exclusive changes it.
enum class mode { windowed,borderless,exclusive };
struct extent {
    int width{},height{};
    constexpr bool operator==(const extent &) const noexcept = default;
};
struct cursor_state {
    bool hidden{},confined{},dragging{};
    void request(bool active,bool visible,bool clip,bool drag) noexcept {
        hidden=active && !visible;
        confined=active && clip;
        dragging=active && drag;
    }
};
template<class Place,class Undo>
hoshino::result<void> place_window(Place place,Undo undo) noexcept {
    auto placed=place();
    if(!placed) undo()??;
    return placed;
}
// A modal move or resize loop owns the window thread. Keep frames running from its timer.
enum class modal_activity { normal, move, resize, menu };
struct modal_relay {
    static constexpr UINT_PTR timer_id=0x6d6f6461; // "moda"
    void* context{};
    void (*step)(void*) noexcept{};
    bool running{};
    // WM_ENTERSIZEMOVE or WM_ENTERMENULOOP: whether to start the timer.
    bool enter() noexcept {return !running && (running=step!=nullptr);}
    // WM_EXITSIZEMOVE or WM_EXITMENULOOP: whether to stop it.
    bool exit() noexcept {return std::exchange(running,false);}
    // WM_TIMER: whether the timer was the relay's (its step ran).
    bool tick(WPARAM id) noexcept {
        if(id!=timer_id || !running || !step) return false;
        step(context);
        return true;
    }
};
class window : private cursor_state {
    HWND handle{};
    sink target{};
    modal_relay modal{};
    modal_activity activity{};
    bool window_keys{}, pointer_buttons{}, fixed{}, desktop_sized{};
    extent requested{};
    static constexpr DWORD framed(bool locked) noexcept {
        return locked ? WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME|WS_MAXIMIZEBOX) : WS_OVERLAPPEDWINDOW;
    }
    bool pumping{}; // inside pump(): a nested call (from a step or a sink) returns at once
    std::array<wchar_t,32> exclusive{};
    DEVMODEW original{};
    DPI_AWARENESS_CONTEXT prior_dpi{};
    wchar_t lead{};
    void emit(kind k,int x=0,int y=0) noexcept {target.receive({std::uint64_t(hoshino::clock::qpc()),0,k,0,x,y});}
    void character(wchar_t c) noexcept {
        if(c>=0xd800 && c<=0xdbff) {lead=c;return;}
        if(c>=0xdc00 && c<=0xdfff) {
            if(lead) emit(kind::text,65536+((lead-0xd800)<<10)+c-0xdc00);
        } else emit(kind::text,c);
        lead=0;
    }
    void confine() noexcept {
        if(!confined || GetForegroundWindow()!=handle) return;
        RECT r{};
        if(GetClientRect(handle,&r)) {
            MapWindowPoints(handle,nullptr,reinterpret_cast<POINT*>(&r),2);
            (void)native::checked::ClipCursor(&r);
        }
    }
    void relinquish() noexcept {
        lead=0;
        if(confined) (void)native::checked::ClipCursor(nullptr);
        if(hidden) SetCursor(LoadCursorW(nullptr,MAKEINTRESOURCEW(32512)));
        request(false,true,false,false);
        if(handle && GetCapture()==handle) ReleaseCapture();
    }
    static LRESULT CALLBACK proc(HWND h,UINT m,WPARAM w,LPARAM l) noexcept {
        if(m==WM_NCCREATE) SetWindowLongPtrW(h,GWLP_USERDATA,
            reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams));
        auto self=reinterpret_cast<window*>(GetWindowLongPtrW(h,GWLP_USERDATA));
        if(self) switch(m) {
        case WM_CLOSE:self->relinquish();(void)self->reset_mode();self->emit(kind::close);return 0;
        case WM_CANCELMODE:self->relinquish();break;
        case WM_CAPTURECHANGED:if(reinterpret_cast<HWND>(l)!=h) self->relinquish();break;
        case WM_SETFOCUS:self->emit(kind::focus,1);self->confine();break;
        case WM_KILLFOCUS:self->relinquish();
            self->emit(kind::focus);break;
        case WM_MOVE:self->confine();if(self->fixed || self->desktop_sized) self->emit(kind::move);break;
        case WM_SIZE:
            if(w==SIZE_MINIMIZED) self->relinquish();
            self->emit(kind::resize,w==SIZE_MINIMIZED?0:LOWORD(l),w==SIZE_MINIMIZED?0:HIWORD(l));
            self->confine();break;
        case WM_DISPLAYCHANGE:self->emit(kind::display);break;
        case WM_SYSCOMMAND:
            if((self->fixed || self->desktop_sized) && ((w&0xfff0)==SC_SIZE || (w&0xfff0)==SC_MAXIMIZE)) return 0;
            if ((w & 0xfff0) == SC_MOVE) self->activity=modal_activity::move;
            if ((w & 0xfff0) == SC_SIZE) self->activity=modal_activity::resize;
            break;
        case WM_ENTERSIZEMOVE:case WM_ENTERMENULOOP:
            if(m==WM_ENTERMENULOOP) self->activity=modal_activity::menu;
            if(self->modal.enter()) SetTimer(h,modal_relay::timer_id,USER_TIMER_MINIMUM,nullptr);
            break;
        case WM_EXITSIZEMOVE:case WM_EXITMENULOOP:
            self->activity=modal_activity::normal;
            if(self->modal.exit()) KillTimer(h,modal_relay::timer_id);
            break;
        case WM_TIMER:if(self->modal.tick(w)) return 0;break;
        case WM_DPICHANGED:{
            auto& r=*reinterpret_cast<RECT*>(l);
            self->emit(kind::dpi,LOWORD(w));
            if(self->desktop_sized) return 0; // a DPI suggestion must not shrink the desktop
            if(self->fixed) {
                RECT frame{0,0,self->requested.width,self->requested.height};
                if(AdjustWindowRectExForDpi(&frame,framed(true),FALSE,0,LOWORD(w)))
                    (void)native::checked::SetWindowPos(h,nullptr,r.left,r.top,frame.right-frame.left,frame.bottom-frame.top,SWP_NOACTIVATE|SWP_NOZORDER);
            } else (void)native::checked::SetWindowPos(h,nullptr,r.left,r.top,r.right-r.left,r.bottom-r.top,SWP_NOACTIVATE|SWP_NOZORDER);
            return 0;
        }
        case WM_SETCURSOR:if(self->hidden && LOWORD(l)==HTCLIENT){SetCursor(nullptr);return TRUE;}break;
        case WM_LBUTTONDOWN:case WM_LBUTTONUP:
            if (self->pointer_buttons)
                self->target.receive({std::uint64_t(hoshino::clock::qpc()),0,kind::pointer,m==WM_LBUTTONDOWN?1u:2u,
                              GET_X_LPARAM(l),GET_Y_LPARAM(l)});
            break;
        case WM_MOUSEMOVE:self->emit(kind::pointer,GET_X_LPARAM(l),GET_Y_LPARAM(l));break;
        case WM_KEYDOWN:case WM_KEYUP:case WM_SYSKEYDOWN:case WM_SYSKEYUP:
            if (self->window_keys && w<256) {
                const bool up=m==WM_KEYUP || m==WM_SYSKEYUP;
                const unsigned scan=(unsigned(l)>>16)&0x1ffu;
                self->target.receive({std::uint64_t(hoshino::clock::qpc()),0,kind::key,scan,int(!up),0,0,1,
                              unsigned(up)|((scan>>8)<<1),0,unsigned(w)});
            }
            break; // preserve normal system-key processing, including Alt+F4
        case WM_CHAR:self->character(w);return 0;
        case WM_IME_ENDCOMPOSITION:self->emit(kind::composition,-1);break;
        case WM_IME_COMPOSITION:if(l&GCS_COMPSTR) {
            auto im=ImmGetContext(h);
            if(im) {
                wchar_t buffer[512];
                auto n=ImmGetCompositionStringW(im,GCS_COMPSTR,nullptr,0);
                if(n>=0 && n<=int(sizeof buffer)) n=ImmGetCompositionStringW(im,GCS_COMPSTR,buffer,sizeof buffer);
                else n=-1;
                self->emit(kind::composition,n<0?-2:0,n/2);
                for(int i=0;i<n/2;++i) self->emit(kind::composition,i+1,buffer[i]);
                ImmReleaseContext(h,im);
            }
        }break;
        }
        return DefWindowProcW(h,m,w,l);
    }
    hoshino::result<void> reset_mode() noexcept {
        if(exclusive[0] && ChangeDisplaySettingsExW(exclusive.data(),&original,nullptr,0,nullptr)!=DISP_CHANGE_SUCCESSFUL)
            return failure(ERROR_GEN_FAILURE);
        exclusive={};
        return {};
    }
public:
    // Optional pointer codes 1 and 2 report left button down and up in client pixels.
    void pointer_messages(bool enabled) noexcept {pointer_buttons=enabled;}
    // Opt in for focused, layout-translated keyboard controls. Applications
    // consuming Raw Input for the same keys should leave this disabled.
    void keyboard_messages(bool enabled) noexcept {window_keys=enabled;}
    window()=default;
    window(const window&)=delete;
    ~window() { (void)shutdown(); }
    hoshino::result<void> shutdown() noexcept {
        relinquish();
        if(modal.exit() && handle) KillTimer(handle,modal_relay::timer_id); // a step may shut down
        auto restored=reset_mode();
        if(handle) {native::checked::DestroyWindow(handle)??;handle=nullptr;}
        if(prior_dpi) {
            (void)(native::checked::SetThreadDpiAwarenessContext(prior_dpi)??);
            prior_dpi=nullptr;
        }
        return restored;
    }
    hoshino::result<void> open(const wchar_t* title,int width,int height,sink events,bool show=true) noexcept {
        if(handle || prior_dpi || !events || width<=0 || height<=0) return failure(ERROR_INVALID_PARAMETER);
        target=events;
        prior_dpi=native::checked::SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)??;
        auto opened=create(title,width,height,show);
        if(!opened) shutdown()??;
        return opened;
    }
private:
    hoshino::result<void> create(const wchar_t* title,int width,int height,bool show) noexcept {
        WNDCLASSW wc{};wc.lpfnWndProc=proc;wc.hInstance=GetModuleHandleW(nullptr);
        wc.hCursor=LoadCursorW(nullptr,MAKEINTRESOURCEW(32512));wc.lpszClassName=L"Nangong.Primary";
        if(!RegisterClassW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return failure();
        RECT r{0,0,width,height};
        if(!AdjustWindowRectExForDpi(&r,WS_OVERLAPPEDWINDOW,FALSE,0,GetDpiForSystem())) return failure();
        handle=native::checked::CreateWindowExW(0,wc.lpszClassName,title,WS_OVERLAPPEDWINDOW,CW_USEDEFAULT,CW_USEDEFAULT,
            r.right-r.left,r.bottom-r.top,nullptr,nullptr,wc.hInstance,this)??;
        emit(kind::dpi,GetDpiForWindow(handle));
        if(show) ShowWindow(handle,SW_SHOW);
        return {};
    }
public:
    modal_activity active_modal() const noexcept {return modal.running?activity:modal_activity::normal;}
    hoshino::surface_handles surface() const noexcept {return {std::uintptr_t(GetModuleHandleW(nullptr)),std::uintptr_t(handle)};}
    // Current client size in physical pixels, for swapchain creation and resize recovery without
    // depending on the WM_SIZE sent during open(). A minimized window reports 0 x 0.
    hoshino::result<extent> client_size() const noexcept {
        if(!handle) return failure(ERROR_INVALID_WINDOW_HANDLE);
        RECT r{};
        native::checked::GetClientRect(handle,&r)??;
        return extent{r.right-r.left,r.bottom-r.top};
    }
    struct monitor_info {
        constexpr bool operator==(const monitor_info &) const noexcept = default;
        display desktop{};
        int left{},top{},work_width{},work_height{};
        extent frame{};
    };
    hoshino::result<monitor_info> monitor() const noexcept {
        auto id=hoshino::win32::nearest_monitor(handle)??;
        MONITORINFOEXW info{};
        hoshino::win32::query_monitor_info(id,&info)??;
        auto &r=info.rcMonitor,&w=info.rcWork;
        monitor_info out{};
        auto &d=out.desktop;
        std::copy_n(info.szDevice,d.name.size(),d.name.begin());
        d.x=r.left;d.y=r.top;d.width=r.right-r.left;d.height=r.bottom-r.top;
        DEVMODEW current{};
        hoshino::win32::enum_display_settings(info.szDevice,&current)??;
        d.hz=current.dmDisplayFrequency;
        RECT border{};
        if(!AdjustWindowRectExForDpi(&border,framed(true),FALSE,0,GetDpiForWindow(handle))) return failure();
        out.frame={int(border.right-border.left),int(border.bottom-border.top)};
        out.left=w.left;out.top=w.top;out.work_width=w.right-w.left;out.work_height=w.bottom-w.top;
        return out;
    }
    hoshino::result<void> configure(mode style,const display& d,bool lock_size=false) noexcept {
        if(!handle || d.width<=0 || d.height<=0 || d.name.back()) return failure(ERROR_INVALID_PARAMETER);
        relinquish();
        reset_mode()??;
        auto previous=GetWindowLongPtrW(handle,GWL_STYLE);
        if(style==mode::exclusive) {
            original={};original.dmSize=sizeof original;
            if(!d.name[0]) return failure(ERROR_INVALID_PARAMETER);
            hoshino::win32::enum_display_settings(d.name.data(),&original)??;
            DEVMODEW m{};m.dmSize=sizeof m;m.dmPelsWidth=d.width;m.dmPelsHeight=d.height;
            m.dmDisplayFrequency=d.hz;m.dmFields=DM_PELSWIDTH|DM_PELSHEIGHT|DM_DISPLAYFREQUENCY;
            if(ChangeDisplaySettingsExW(d.name.data(),&m,nullptr,CDS_FULLSCREEN,nullptr)!=DISP_CHANGE_SUCCESSFUL)
                return failure(ERROR_NOT_SUPPORTED);
            exclusive=d.name;
        }
        auto flags=style==mode::windowed?framed(lock_size):WS_POPUP;
        // d.width and d.height always describe the client area.
        RECT outer{0,0,d.width,d.height};
        if(style==mode::windowed && !AdjustWindowRectExForDpi(&outer,flags,FALSE,0,GetDpiForWindow(handle)))
            return failure();
        auto old_fixed=fixed,old_desktop=desktop_sized;auto old_extent=requested;
        desktop_sized=lock_size && style==mode::borderless;
        fixed=lock_size && style==mode::windowed;
        requested={d.width,d.height};
        SetLastError(0);
        return place_window([&]() noexcept -> hoshino::result<void> {
            if(!SetWindowLongPtrW(handle,GWL_STYLE,flags|(previous&WS_VISIBLE)) && GetLastError()) return failure();
            return native::checked::SetWindowPos(handle,HWND_TOP,d.x,d.y,outer.right-outer.left,outer.bottom-outer.top,SWP_FRAMECHANGED|SWP_SHOWWINDOW);
        },[&]() noexcept {
            fixed=old_fixed;desktop_sized=old_desktop;requested=old_extent;
            SetWindowLongPtrW(handle,GWL_STYLE,previous);
            return reset_mode();
        });
    }
    void maximize() noexcept {ShowWindow(handle,SW_MAXIMIZE);}
    void minimize() noexcept {ShowWindow(handle,SW_MINIMIZE);}
    void restore() noexcept {ShowWindow(handle,SW_RESTORE);}
    void pump() noexcept {
        if(pumping) return;
        pumping=true;
        MSG msg;
        while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
            if(msg.message==WM_QUIT) emit(kind::close);
            TranslateMessage(&msg);DispatchMessageW(&msg);
        }
        pumping=false;
    }
    template<class Step> requires std::is_nothrow_invocable_v<std::remove_reference_t<Step>&>
    void pump(Step&& step) noexcept {
        if(pumping) return;
        using S=std::remove_reference_t<Step>;
        if constexpr(std::is_function_v<S>) { // a plain function: relay through a pointer object
            S* function=step;
            pump(function);
            return;
        }
        modal.context=const_cast<void*>(static_cast<const volatile void*>(std::addressof(step)));
        modal.step=+[](void* p) noexcept {(*static_cast<S*>(p))();};
        pump();
        if(modal.exit() && handle) KillTimer(handle,modal_relay::timer_id);
        modal.step=nullptr;modal.context=nullptr;
    }
    void cursor(bool visible,bool clip,bool drag=false) noexcept {
        if(!handle || GetForegroundWindow()!=handle || IsIconic(handle)) {relinquish();return;}
        if(!drag && GetCapture()==handle) ReleaseCapture();
        request(true,visible,clip,drag);
        if(clip) confine();else (void)native::checked::ClipCursor(nullptr);
        if(drag) SetCapture(handle);
        SetCursor(visible?LoadCursorW(nullptr,MAKEINTRESOURCEW(32512)):nullptr);
    }
    hoshino::result<void> candidate(int x,int y) noexcept {
        auto im=ImmGetContext(handle);
        if(!im) return failure();
        CANDIDATEFORM f{0,CFS_CANDIDATEPOS,{x,y},{}};
        bool ok=ImmSetCandidateWindow(im,&f);ImmReleaseContext(handle,im);
        if(!ok) return failure();
        return {};
    }
    hoshino::result<void> copy(std::wstring_view text) noexcept {
        native::checked::OpenClipboard(handle)??;
        defer { (void)CloseClipboard(); };
        native::checked::EmptyClipboard()??;
        auto mem=GlobalAlloc(GMEM_MOVEABLE,(text.size()+1)*sizeof(wchar_t));
        if(!mem) return failure();
        errdefer { (void)GlobalFree(mem); };
        {
            auto block=native::checked::GlobalLock(mem)??;
            defer { (void)GlobalUnlock(mem); };
            auto p=static_cast<wchar_t*>(block);
            std::copy(text.begin(),text.end(),p);p[text.size()]=0;
        }
        (void)native::checked::SetClipboardData(CF_UNICODETEXT,mem)??;
        return {};
    }
    hoshino::result<std::size_t> paste(std::span<wchar_t> out) noexcept {
        native::checked::OpenClipboard(handle)??;
        defer { (void)CloseClipboard(); };
        auto mem=native::checked::GetClipboardData(CF_UNICODETEXT)??;
        auto block=native::checked::GlobalLock(mem)??;
        defer { (void)GlobalUnlock(mem); };
        auto p=static_cast<const wchar_t*>(block);
        auto n=std::find(p,p+GlobalSize(mem)/sizeof(wchar_t),L'\0')-p;
        if(std::size_t(n)<=out.size()) std::copy_n(p,n,out.data());
        if(std::size_t(n)>out.size()) return failure(ERROR_INSUFFICIENT_BUFFER);
        return n;
    }
};

struct window_state {
    int width{},height{},dpi=96,x{},y{};
    bool focused{},closing{},display_changed{},minimized{};
    bool active() const noexcept {return focused && !closing && !minimized;}
    void apply(source r) noexcept {
        match (r.type) {
            case kind::resize => { width=r.x;height=r.y;minimized=width<=0 || height<=0; }
            case kind::dpi => { if(r.x>0) dpi=r.x; }
            case kind::focus => { focused=r.x!=0; }
            case kind::pointer => { x=r.x;y=r.y; }
            case kind::close => { closing=true;focused=false; }
            case kind::display => { display_changed=true; }
            // Device, text and movement reports carry no window state.
            case kind::mouse or kind::key or kind::button or kind::axis or kind::hat or kind::arrival or
                 kind::removal or kind::text or kind::composition or kind::move => {}
        }
    }
    float logical(int pixels) const noexcept {return pixels*96.f/dpi;}
};
}
