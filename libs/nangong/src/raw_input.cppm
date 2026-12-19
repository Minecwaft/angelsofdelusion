module;
#include <windows.h>
#include <hidsdi.h>
#include <hidpi.h>
export module nangong:raw_input;
import std;
import std.effects.win32;
import hoshino;
import :events;

import :native;

namespace nangong {
struct hid_state {
    struct field {
        unsigned page{},usage{},bits{},id{};
        int low{},high{};
        bool button{},down{};
    };
    alignas(8) std::array<std::byte,16384> descriptor;
    std::array<field,512> fields{};
    unsigned count{};
    bool numbered{};
    PHIDP_PREPARSED_DATA data() noexcept {return reinterpret_cast<PHIDP_PREPARSED_DATA>(descriptor.data());}
    bool load(HANDLE h) noexcept {
        UINT bytes=descriptor.size();
        if(!native::checked::GetRawInputDeviceInfoW(h,RIDI_PREPARSEDDATA,descriptor.data(),&bytes)) return false;
        HIDP_CAPS caps{};
        if(HidP_GetCaps(data(),&caps)!=HIDP_STATUS_SUCCESS || caps.NumberInputDataIndices>fields.size()) return false;
        count=caps.NumberInputDataIndices;
        fields={};numbered=false;
        auto read=[&]<class Cap>(USHORT n,auto fn,bool button) {
            std::array<Cap,256> list;
            if(!n) return true;
            if(n>list.size() || fn(HidP_Input,list.data(),&n,data())!=HIDP_STATUS_SUCCESS) return false;
            for(unsigned i=0;i<n;++i) {
                auto& c=list[i];
                numbered|=c.ReportID!=0;
                unsigned start=c.IsRange?c.Range.DataIndexMin:c.NotRange.DataIndex;
                unsigned end=c.IsRange?c.Range.DataIndexMax:start;
                if(end>=count || end<start) return false;
                for(unsigned j=start;j<=end;++j) {
                    auto& f=fields[j];
                    f.page=c.UsagePage;f.usage=c.IsRange?c.Range.UsageMin+j-start:c.NotRange.Usage;
                    f.id=c.ReportID;f.button=button;
                    if constexpr(std::same_as<Cap,HIDP_VALUE_CAPS>) {
                        f.bits=c.BitSize; f.low=c.LogicalMin; f.high=c.LogicalMax;
                    }
                }
            }
            return true;
        };
        return read.template operator()<HIDP_VALUE_CAPS>(caps.NumberInputValueCaps,HidP_GetValueCaps,false)
            && read.template operator()<HIDP_BUTTON_CAPS>(caps.NumberInputButtonCaps,HidP_GetButtonCaps,true);
    }
    bool parse(sink out,report r,char* buf,unsigned bytes) noexcept {
        std::array<HIDP_DATA,512> values;
        ULONG n=values.size();
        if(!bytes || HidP_GetData(HidP_Input,values.data(),&n,data(),buf,bytes)!=HIDP_STATUS_SUCCESS) return false;
        unsigned id=numbered?static_cast<unsigned char>(*buf):0;
        // Reject a malformed index before delivering any part of the report.
        if(n>values.size()) return false;
        for(unsigned i=0;i<n;++i) if(values[i].DataIndex>=count) return false;
        std::bitset<512> pressed;
        for(unsigned i=0;i<n;++i) {
            auto j=values[i].DataIndex;
            auto& f=fields[j];
            if(f.button) { pressed[j]=values[i].On!=0;continue; }
            r.type=f.page==1 && f.usage==0x39?kind::hat:kind::axis;
            r.code=j;r.page=f.page;r.usage=f.usage;r.low=f.low;r.high=f.high;
            unsigned v=values[i].RawValue;
            if(f.low<0 && f.bits && f.bits<32) {
                auto sign=1u<<(f.bits-1);
                v=(v^sign)-sign;
            }
            r.x=int(v);out.receive(r);
        }
        for(unsigned j=0;j<count;++j) {
            auto& f=fields[j];
            if(f.button && f.id==id && f.down!=pressed[j]) {
                f.down=pressed[j];
                out.receive({r.time,r.device,kind::button,j,int(f.down),0,0,1,0,f.page,f.usage});
            }
        }
        return true;
    }
};
}

export namespace nangong {
enum class strategy { individual,buffered,hybrid };
namespace detail {
enum class progress { drained, remove_one, failed };
constexpr progress after_batch(unsigned records,bool fault) noexcept {
    return fault ? progress::failed : records ? progress::drained : progress::remove_one;
}
static_assert(after_batch(0,false)==progress::remove_one);
static_assert(after_batch(2,false)==progress::drained);
static_assert(after_batch(0,true)==progress::failed);
}
class capture {
    inline static std::atomic_flag registered{};
    hoshino::win32::owned_handle stop,worker,ready,release;
    sink out{};
    strategy policy{};
    std::atomic<unsigned> fault{};
    struct device { HANDLE handle{}; bool active{},ignored{}; hid_state hid; };
    // Reserve independent capacity for keyboards and mice even under HID churn.
    static constexpr unsigned hid_limit=64, slot_count=hid_limit+32;
    std::atomic<unsigned> dropped{};
    hoshino::memory::fixed_array<device> slots;
    alignas(8) std::array<std::byte,65536> buffer;
    device* find(HANDLE h) noexcept {
        for(auto& d:slots) if(d.active && d.handle==h) return &d;
        return nullptr;
    }
    void decode(RAWINPUT& raw) noexcept {
        auto h=raw.header.hDevice;
        report r{std::uint64_t(hoshino::clock::qpc()),std::uintptr_t(h)};
        auto d=find(h);
        if(!d) {
            const bool hid=raw.header.dwType==RIM_TYPEHID;
            auto all=std::span{slots.data(),slots.size()};
            auto pool=hid ? all.first(hid_limit) : all.subspan(hid_limit);
            for(auto& s:pool) if(!s.active) { d=&s;break; }
            if(!d){++dropped;return;}
            d->active=true;d->handle=h;
            d->ignored=hid && !d->hid.load(h);
            if(d->ignored){++dropped;return;}
            out.receive({r.time,r.device,kind::arrival,raw.header.dwType,int(r.device),int(r.device>>32)});
        }
        if(d->ignored) return;
        if(raw.header.dwType==RIM_TYPEMOUSE) {
            auto& m=raw.data.mouse;
            r.type=kind::mouse;r.x=m.lLastX;r.y=m.lLastY;
            r.code=m.usButtonFlags;r.flags=m.usFlags;r.low=SHORT(m.usButtonData);
            out.receive(r);
        } else if(raw.header.dwType==RIM_TYPEKEYBOARD) {
            auto& k=raw.data.keyboard;
            if(k.MakeCode==0xffu) {++dropped;return;}
            if(k.VKey==255) return;
            r.type=kind::key;r.flags=k.Flags;r.usage=k.VKey;
            r.code=(k.MakeCode?k.MakeCode:MapVirtualKeyW(k.VKey,MAPVK_VK_TO_VSC)) |
                ((k.Flags&(RI_KEY_E0|RI_KEY_E1))<<7);
            r.x=!(k.Flags&RI_KEY_BREAK);out.receive(r);
        } else {
            auto& hdata=raw.data.hid;
            for(unsigned i=0;i<hdata.dwCount;++i)
                if(!d->hid.parse(out,r,reinterpret_cast<char*>(hdata.bRawData+i*hdata.dwSizeHid),hdata.dwSizeHid))
                {
                    d->ignored=true;
                    ++dropped;
                    out.receive({r.time,r.device,kind::removal});
                    break;
                }
        }
    }
    unsigned batch() noexcept {
        // MinGW's 64-bit RAWINPUT_ALIGN macro refers to this SDK typedef.
        using QWORD=std::uint64_t;
        UINT bytes=buffer.size();
        auto* p=reinterpret_cast<RAWINPUT*>(buffer.data());
        auto n=native::checked::GetRawInputBuffer(p,&bytes,sizeof(RAWINPUTHEADER));
        if(!n) {if(n.error().value()!=ERROR_INSUFFICIENT_BUFFER) fault=n.error().value();return 0;}
        for(unsigned i=0;i<*n;++i) { decode(*p);p=NEXTRAWINPUTBLOCK(p); }
        return *n;
    }
    void run(HWND h) noexcept {
        RAWINPUTDEVICE devices[]={{1,2,RIDEV_DEVNOTIFY,h},{1,6,RIDEV_DEVNOTIFY,h},
            {1,4,RIDEV_DEVNOTIFY,h},{1,5,RIDEV_DEVNOTIFY,h},{1,8,RIDEV_DEVNOTIFY,h}};
        auto registration=native::checked::RegisterRawInputDevices(devices,std::size(devices),sizeof(RAWINPUTDEVICE));
        if(!registration) fault=registration.error().value();
        hoshino::win32::signal(ready.get());
        if(!registration) return;
        HANDLE waits[]={stop.get(),release.get()};
        while(!fault) {
            auto wake=MsgWaitForMultipleObjectsEx(2,waits,INFINITE,QS_ALLINPUT,MWMO_INPUTAVAILABLE);
            if(wake==WAIT_OBJECT_0) break;
            const bool blurred=wake==WAIT_OBJECT_0+1;
            if(!blurred && wake!=WAIT_OBJECT_0+2) {fault=ERROR_GEN_FAILURE;break;}
            MSG m;
            for(unsigned i=0;i<256 && !fault && PeekMessageW(&m,nullptr,0,0,PM_NOREMOVE);++i) {
                if(m.message==WM_INPUT && policy==strategy::buffered) {
                    const auto records=batch();
                    const auto next=detail::after_batch(records,fault!=0);
                    if(next==detail::progress::drained) continue;
                    if(next==detail::progress::failed) break;
                    // No progress. Remove and decode the next actual message once.
                }
                if(!PeekMessageW(&m,nullptr,0,0,PM_REMOVE)) break;
                if(m.message==WM_INPUT_DEVICE_CHANGE && m.wParam==GIDC_REMOVAL) {
                    if(auto d=find(reinterpret_cast<HANDLE>(m.lParam))) {
                        d->active=false;
                        if(!d->ignored) out.receive({std::uint64_t(hoshino::clock::qpc()),std::uintptr_t(d->handle),kind::removal});
                    }
                }
                if(m.message==WM_INPUT) {
                    UINT bytes=buffer.size();
                    auto read=native::checked::GetRawInputData(reinterpret_cast<HRAWINPUT>(m.lParam),RID_INPUT,
                        buffer.data(),&bytes,sizeof(RAWINPUTHEADER));
                    if(!read) ++dropped;
                    else decode(*reinterpret_cast<RAWINPUT*>(buffer.data()));
                    DefWindowProcW(h,m.message,m.wParam,m.lParam);
                    if(policy==strategy::hybrid) batch();
                } else DispatchMessageW(&m);
            }
            // Input queued before the focus loss drains first, so the release request stays last.
            if(blurred) out.receive({std::uint64_t(hoshino::clock::qpc()),0,kind::focus});
        }
        for(auto& d:devices){d.dwFlags=RIDEV_REMOVE;d.hwndTarget=nullptr;}
        (void)native::checked::RegisterRawInputDevices(devices,std::size(devices),sizeof(RAWINPUTDEVICE));
    }
    static DWORD WINAPI entry(void* arg) noexcept {
        auto& self=*static_cast<capture*>(arg);
        auto h=native::checked::CreateWindowExW(0,L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(!h){ self.fault=h.error().value();hoshino::win32::signal(self.ready.get());return 1; }
        self.run(*h);
        (void)native::checked::DestroyWindow(*h);
        return 0;
    }
    bool owner{};
public:
    capture()=default;
    capture(const capture&)=delete;
    ~capture() { shutdown(); }
    void shutdown() noexcept {
        if(worker) {
            hoshino::win32::signal(stop.get());
            WaitForSingleObject(worker.get(),INFINITE);
            worker.reset();
        }
        stop.reset();
        ready.reset();
        release.reset();
        if(owner) {
            for(auto& d:slots) if(d.active && !d.ignored) {
                d.active=false;
                out.receive({std::uint64_t(hoshino::clock::qpc()),std::uintptr_t(d.handle),kind::removal});
            }
            slots={};
            owner=false;
            registered.clear();
        }
    }
    // Release held controls on focus loss. Raw Input misses releases in other windows.
    void release_held() noexcept { if(release) hoshino::win32::signal(release.get()); }
    unsigned ignored_reports() const noexcept { return dropped.load(std::memory_order_relaxed); }
    hoshino::result<void> status() const noexcept {
        if(auto e=fault.load()) return failure(e);
        return {};
    }
    hoshino::result<void> start(sink events,strategy how=strategy::hybrid) noexcept {
        if(!events || registered.test_and_set()) return failure(ERROR_BUSY);
        owner=true;out=events;policy=how;fault=0;
        dropped=0;
        auto started=initialize();
        if(!started) shutdown();
        return started;
    }
private:
    hoshino::result<void> initialize() noexcept {
        slots=hoshino::memory::fixed_array<device>::open(slot_count)??;
        stop=hoshino::win32::make_event(true)??;
        ready=hoshino::win32::make_event(true)??;
        release=hoshino::win32::make_event()??;
        worker=hoshino::win32::start_thread(entry,this,L"nangong raw input")??;
        if(WaitForSingleObject(ready.get(),INFINITE)!=WAIT_OBJECT_0) return failure();
        return status();
    }
};

inline hoshino::result<unsigned> enumerate(std::span<descriptor> out) noexcept {
    hoshino::memory::fixed_array<RAWINPUTDEVICELIST> list;
    UINT n=0;
    for(unsigned attempt=0; ; ++attempt) {
        UINT count=0;
        (void)(native::checked::GetRawInputDeviceList(nullptr,&count,sizeof(RAWINPUTDEVICELIST))??);
        if(!count) return 0;
        if(count>out.size()) return failure(ERROR_INSUFFICIENT_BUFFER);
        list=hoshino::memory::fixed_array<RAWINPUTDEVICELIST>::open(count)??;
        auto read=native::checked::GetRawInputDeviceList(list.get(),&count,sizeof(RAWINPUTDEVICELIST));
        if(read) { n=*read; break; }
        if(attempt==2 || read.error().value()!=ERROR_INSUFFICIENT_BUFFER)
            return std::unexpected(read.error());
    }
    if(n>out.size()) return failure(ERROR_INSUFFICIENT_BUFFER);
    unsigned written=0;
    for(unsigned i=0;i<n;++i) {
        auto& d=out[written];auto h=list[i].hDevice;
        d={std::uintptr_t(h),list[i].dwType};
        // A device can disconnect between the list and these queries, or report a path longer than the buffer.
        UINT length=d.path.size();
        if(!native::checked::GetRawInputDeviceInfoW(h,RIDI_DEVICENAME,d.path.data(),&length)) {d={};continue;}
        RID_DEVICE_INFO info{sizeof info};length=sizeof info;
        if(!native::checked::GetRawInputDeviceInfoW(h,RIDI_DEVICEINFO,&info,&length)) {d={};continue;}
        ++written;
        if(d.type==RIM_TYPEHID) {
            // Cold enumeration only. Exclusive collections may deny even metadata access.
            auto file=native::checked::CreateFileW(d.path.data(),0,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr);
            if(file) {
                hoshino::win32::owned_handle collection{*file};
                if(!HidD_GetSerialNumberString(collection.get(),d.serial.data(),sizeof d.serial)) d.serial={};
            }
            d.vendor=info.hid.dwVendorId;d.product=info.hid.dwProductId;
            d.page=info.hid.usUsagePage;d.usage=info.hid.usUsage;
        } else if(d.type==RIM_TYPEMOUSE) d.buttons=info.mouse.dwNumberOfButtons;
        else d.buttons=info.keyboard.dwNumberOfKeysTotal;
    }
    return written;
}

// The capture thread owns ingest. The window pump has its own queue and
// must never publish to either capture queue.
template<unsigned Capacity=16384,unsigned N=32> class input {
    devices<N> registry;
    using baseline=physical_baseline<N>;
    struct transfer {
        baseline snapshot{};
        std::atomic<std::uint64_t> ready{};
    };
    struct physical_storage {baseline current{};transfer game{},interface_state{};};
    std::unique_ptr<physical_storage> physical=std::make_unique<physical_storage>();
    mutable std::atomic<std::uint64_t> stale{},rejected{};
    std::uint64_t origin;
    hoshino::trace_ref<diagnostic> trace;
public:
    events<Capacity> gameplay,ui;
private:
    capture native;
public:
    // `start`: the QPC value input times count from; by default the process timeline
    // (hoshino::clock::origin), shared with doro and sunna.
    explicit input(std::uint64_t start=static_cast<std::uint64_t>(hoshino::clock::origin()),
                   hoshino::trace_ref<diagnostic> t={},bool game=true,bool interface_enabled=false)
        :origin(start),trace(t),gameplay(game),ui(interface_enabled){}
    [[=hoshino::hot]] void ingest(source r,std::uint64_t published=0) noexcept {
        if(r.type==kind::focus && !r.device) {release_all(r.time,published);return;}
        r.source_time=std::saturating_sub(r.source_time,origin);
        r.time=std::saturating_sub(r.time,origin);
        auto game_epoch=gameplay.epoch_id(),ui_epoch=ui.epoch_id();
        auto e=registry.ingest(r);
        if(!e){++rejected;trace.on_trace({e.error()==error::devices_full?anomaly::devices_full:anomaly::unknown_device,0});return;}
        auto snapshot=[&](transfer& dest,std::uint64_t epoch) noexcept {
            if(!(epoch&3) && dest.ready.load(std::memory_order_relaxed)!=epoch) {
                dest.snapshot=physical->current;
                dest.ready.store(epoch,std::memory_order_release);
            }
        };
        snapshot(physical->game,game_epoch);snapshot(physical->interface_state,ui_epoch);
        auto slot=e->device.slot;
        auto& controls=physical->current.controls[slot];
        controls.apply(*e);
        physical->current.motion[slot]=e->type==kind::removal ? checkpoint{} : registry.motion(slot);
        if(e->type==kind::removal) controls={};
        auto at=std::saturating_sub(published,origin);
        bool first{};
        if(!gameplay.push(*e,at,&first,game_epoch) && first) trace.on_trace({anomaly::overflow,e->sequence,false});
        if(!ui.push(*e,at,&first,ui_epoch) && first) trace.on_trace({anomaly::overflow,e->sequence,true});
    }
private:
    // Capture thread only. Copies first: each synthetic report updates the live state. time and
    // published are raw QPC values (the focus report is diverted before origin is subtracted), so
    // each synthetic report subtracts origin exactly once in ingest().
    [[=hoshino::hot]] void release_all(std::uint64_t time,std::uint64_t published) noexcept {
        for(unsigned slot=0;slot<N;++slot) {
            const auto token=registry.token(slot);
            if(!token) continue;
            const auto &held=physical->current.controls[slot];
            for(unsigned k=0;k<held.keys.size();++k)
                if(held.keys[k]) ingest({time,token,kind::key,k},published);
            for(unsigned b=0;b<held.buttons.size();++b)
                if(held.buttons[b]) ingest({time,token,kind::button,b},published);
            // A hat is digital: centre any hat off neutral (x outside 0..7 decodes to -1).
            // Analog axes keep their last value until the device reports again.
            for(unsigned h=0;h<held.hats.size();++h)
                if(held.hats[h] && held.axes[h]>=0) ingest({time,token,kind::hat,h,-1,0,0,7},published);
            auto up=std::bit_expand(held.mouse,observation::up_bits);
            if(up) ingest({time,token,kind::mouse,up},published);
        }
    }
public:
    // Call after enable and before draining. A quiet producer has no
    // new events, so callers can defer recovery until the next report.
    result<void> read_baseline(bool interface_state,physical_baseline<N>& out) const noexcept {
        auto& dest=interface_state?physical->interface_state:physical->game;
        auto epoch=(interface_state?ui:gameplay).epoch_id();
        if(epoch&3) return std::unexpected(error::discontinuity);
        if(dest.ready.load(std::memory_order_acquire)!=epoch) return std::unexpected(error::busy);
        out=dest.snapshot;return {};
    }
    result<checkpoint> latest(device_id d) const noexcept {
        if(d.slot>=N || !d.generation) return std::unexpected(error::invalid_device);
        auto p=registry.views[d.slot].latest()??;
        if(p.device!=d) {++stale;return std::unexpected(error::invalid_device);}
        return p;
    }
    auto stale_reads() const noexcept {return stale.load();}
    auto rejected_reports() const noexcept {return rejected.load();}
    std::uint64_t busy_reads() const noexcept {
        std::uint64_t n=0;
        for(auto& v:registry.views) n+=v.busy_reads();
        return n;
    }
    // Release on focus loss because Raw Input can miss releases while unfocused.
    void release_held() noexcept {native.release_held();}
    void receive(const source &r) noexcept { ingest(r,hoshino::clock::qpc()); }
    hoshino::result<void> start(strategy how=strategy::hybrid) noexcept {
        return native.start(sink::bind(*this),how);
    }
    void shutdown() noexcept {native.shutdown();}
    auto status() const noexcept {return native.status();}
};
}
