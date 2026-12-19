module;
#define WIN32_LEAN_AND_MEAN 1
#define NOMINMAX 1
#include <windows.h>
#include <gameinput.h>
// Microsoft GameInput for standardized controllers (optional: NANGONG_GAMEINPUT). The provider feeds
// a gamepads<> stream beside Raw Input; nothing pairs the two without an explicit route.
export module nangong.gameinput;
import std;
import hoshino;
import nangong;

namespace nangong::pads {
namespace api=GameInput::v3;
inline hoshino::result<void> checked(HRESULT hr) noexcept {
    if(FAILED(hr)) return std::unexpected(std::error_code(int(hr),std::system_category()));
    return {};
}
}
export namespace nangong::pads {
enum class event { connected,reading,removed };
inline constexpr unsigned arcade_layout=0x80000000u;
struct output_id { std::array<std::byte,sizeof(APP_LOCAL_DEVICE_ID)> bytes; };
struct rumble {
    float low{},high{},left{},right{};
    bool valid() const noexcept {
        for(auto x:{low,high,left,right}) if(!(x>=0 && x<=1)) return false;
        return true;
    }
};
struct sample {
    std::uint64_t token{},source{},capture{};
    std::array<float,6> axes{};
    unsigned buttons{},layout{};
    std::uint16_t vendor{},product{};
    event type{};
};
static_assert(sizeof(sample)<=64 && alignof(sample)<=64);
// Non-owning. Shutdown unregisters callbacks before the bound object is destroyed.
struct [[=hoshino::interface_ref{"sink"}]] sink_protocol {
    void receive(const sample &) noexcept;
    void device(std::uint64_t, output_id, event) noexcept;
};
constexpr hoshino::result<std::uint64_t> timestamp(std::uint64_t stamp,std::uint64_t now,
        std::uint64_t qpc,std::uint64_t frequency) noexcept {
    if(stamp<=now && frequency) {
        auto elapsed=static_cast<unsigned __int128>(now-stamp)*frequency/1000000;
        if(elapsed<=qpc) return qpc-std::uint64_t(elapsed);
    }
    return std::unexpected(std::make_error_code(std::errc::invalid_argument));
}
// The SDK serializes callbacks. A callback has its own consumer queue and
// cannot write into the native Raw Input producer's SPSC queues.
class provider {
    hoshino::win32::com_ptr<api::IGameInput> input;
    api::GameInputCallbackToken devices{},readings{};
    sink out{};
    std::atomic<unsigned> failures{};
    void emit(api::IGameInputDevice* device,std::uint64_t stamp,event type,
              api::GameInputGamepadState pad={}) noexcept {
        const api::GameInputDeviceInfo* info{};
        auto now=input->GetCurrentTimestamp();
        auto qpc=std::uint64_t(hoshino::clock::qpc());
        auto at=timestamp(stamp,now,qpc,hoshino::clock::qpc_frequency());
        if(!checked(device->GetDeviceInfo(&info)) || !info || (!info->gamepadInfo && !info->arcadeStickInfo)) {
            ++failures;return;
        }
        auto key=hoshino::state_hash128(std::as_bytes(std::span{&info->deviceId,1})).lo;
        if(type!=event::reading)
            out.device(key,std::bit_cast<output_id>(info->deviceId),type);
        out.receive({key,at.value_or(0),qpc,{pad.leftThumbstickX,pad.leftThumbstickY,
            pad.rightThumbstickX,pad.rightThumbstickY,pad.leftTrigger,pad.rightTrigger},
            unsigned(pad.buttons),info->gamepadInfo ? unsigned(info->gamepadInfo->supportedLayout) : arcade_layout,info->vendorId,info->productId,type});
    }
    static void CALLBACK device_event(api::GameInputCallbackToken,void* context,api::IGameInputDevice* device,
            std::uint64_t stamp,api::GameInputDeviceStatus status,api::GameInputDeviceStatus) noexcept {
        if (!device) { ++static_cast<provider*>(context)->failures; return; }
        static_cast<provider*>(context)->emit(device,stamp,
            status&api::GameInputDeviceConnected?event::connected:event::removed);
    }
    static void CALLBACK reading(api::GameInputCallbackToken,void* context,api::IGameInputReading* value) noexcept {
        auto& self=*static_cast<provider*>(context);
        api::GameInputGamepadState pad{};
        if(!value) {++self.failures;return;}
        if(!value->GetGamepadState(&pad)) {
            api::GameInputArcadeStickState stick{};
            if(!value->GetArcadeStickState(&stick)) {++self.failures;return;}
            pad.buttons=static_cast<api::GameInputGamepadButtons>(stick.buttons);
        }
        // The reading's device reference is released when the callback returns.
        hoshino::win32::com_ptr<api::IGameInputDevice> device;
        value->GetDevice(device.put());
        if(!device) {++self.failures;return;}
        self.emit(device.get(),value->GetTimestamp(),event::reading,pad);
    }
public:
    provider()=default;
    provider(const provider&)=delete;
    ~provider(){shutdown();}
    unsigned rejected() const noexcept {return failures.load();}
    void shutdown() noexcept {
        if(!input) return;
        if(readings) input->UnregisterCallback(readings);
        if(devices) input->UnregisterCallback(devices);
        input.reset();
        devices=readings=0;
    }
    // Output thread only. Resolve the stable ID per command and release the
    // interface in this call. The owner stops output before shutdown.
    hoshino::result<void> play(output_id id,rumble levels) noexcept {
        if(!input || !levels.valid()) return std::unexpected(std::make_error_code(std::errc::invalid_argument));
        auto local=std::bit_cast<APP_LOCAL_DEVICE_ID>(id);
        hoshino::win32::com_ptr<api::IGameInputDevice> device;
        checked(input->FindDeviceFromId(&local,device.put()))??;
        if(!device) return std::unexpected(std::make_error_code(std::errc::no_such_device));
        api::GameInputRumbleParams params{levels.low,levels.high,levels.left,levels.right};
        const api::GameInputDeviceInfo* info{};
        auto result=checked(device->GetDeviceInfo(&info));
        if(result && (!info || !info->supportedRumbleMotors))
            result=std::unexpected(std::make_error_code(std::errc::not_supported));
        if(result) device->SetRumbleState(&params);
        return result;
    }
    hoshino::result<void> start(sink target) noexcept {
        if(input || !target) return std::unexpected(std::make_error_code(std::errc::invalid_argument));
        out=target;
        checked(api::GameInputCreate(input.put()))??;
        auto kinds=api::GameInputKindGamepad | api::GameInputKindArcadeStick;
        auto r=checked(input->RegisterDeviceCallback(nullptr,kinds,
            api::GameInputDeviceConnected,api::GameInputBlockingEnumeration,this,device_event,&devices));
        if(r) r=checked(input->RegisterReadingCallback(nullptr,kinds,this,reading,&readings));
        if(!r) shutdown();
        return r;
    }
};
}

export namespace nangong {
// Provisional opt-in. Route only explicitly paired devices into logical
// controls. Never infer a Raw Input counterpart from VID/PID alone.
enum class provider_choice { hid,gameinput };
struct provider_route {
    provider_choice selected{};
    device_id native{},standard{};
    bool accepts(provider_choice source,device_id id) const noexcept {
        return id.generation && selected==source && id==(source==provider_choice::hid?native:standard);
    }
};
template<unsigned Capacity=16384,unsigned N=32> class gamepads {
    struct controller {std::uint64_t token{};unsigned buttons{};bool connected{};};
    std::array<controller,N> live{};
    std::atomic<unsigned> invalid{};
    // Focus changes share the callback's single producer. Atomic wait can allocate here.
    std::atomic_flag producing{};
    struct exclusive {
        std::atomic_flag& f;
        explicit exclusive(std::atomic_flag& flag) noexcept:f(flag) {
            while(f.test_and_set(std::memory_order_acquire)) std::this_thread::yield();
        }
        ~exclusive() {f.clear(std::memory_order_release);}
    };
public:
    // Fed only by this class (the provider callback, release_held, shutdown). stream.start() is
    // never called, so stream.release_held() does nothing here: use gamepads::release_held().
    input<Capacity,N> stream;
private:
    pads::provider provider;
public:
    explicit gamepads(std::uint64_t origin=static_cast<std::uint64_t>(hoshino::clock::origin())):stream(origin){}
    using output_callback=std::function_ref<void(std::uint64_t,pads::output_id,pads::event) noexcept>;
    std::optional<output_callback> output;
    auto play(pads::output_id id,pads::rumble levels) noexcept {
        return provider.play(id,levels);
    }
    void receive(const pads::sample &s) noexcept { ingest(s); }
    void device(std::uint64_t token,pads::output_id id,pads::event e) noexcept {
        if (output) (*output)(token,id,e);
    }
    auto start() noexcept { return provider.start(pads::sink::bind(*this)); }
    // Release on focus loss because GameInput can miss releases while unfocused.
    void release_held() noexcept {
        exclusive guard(producing);
        const auto now=std::uint64_t(hoshino::clock::qpc());
        for(auto& d:live) {
            if(!d.connected) continue;
            for(auto held=d.buttons;held;held&=held-1)
                stream.ingest({now,d.token,input_kind::button,unsigned(std::countr_zero(held)),0},now);
            d.buttons=0;
        }
    }
    void shutdown() noexcept {
        provider.shutdown();
        exclusive guard(producing);
        for(auto& d:live) if(d.connected) {
            stream.ingest({std::uint64_t(hoshino::clock::qpc()),d.token,input_kind::removal});
            d={};
        }
    }
    auto rejected() const noexcept {return invalid.load()+provider.rejected();}
    void ingest(const pads::sample& s) noexcept {
        exclusive guard(producing);
        using enum pads::event;
        auto p=std::ranges::find_if(live,[&](auto d){return d.connected && d.token==s.token;});
        auto send=[&](source r) noexcept {
            r.source_time=s.source;
            stream.ingest(r,hoshino::clock::qpc());
        };
        if(s.type==connected) {
            if(p!=live.end()) return;
            p=std::ranges::find(live,false,&controller::connected);
            if(p==live.end()){++invalid;return;}
            *p={s.token,0,true};
            send({s.capture,s.token,input_kind::arrival,s.layout,int(s.token),int(s.token>>32),
                s.vendor,s.product});
            return;
        }
        if(p==live.end()){++invalid;return;}
        if(s.type==removed) {send({s.capture,s.token,input_kind::removal});*p={};return;}
        for(unsigned i=0;i<6;++i)
            if(!(s.axes[i]>=(i<4?-1.f:0.f) && s.axes[i]<=1.f)){++invalid;return;}
        if(s.layout!=pads::arcade_layout) for(unsigned i=0;i<6;++i)
            send({s.capture,s.token,input_kind::axis,i,int(s.axes[i]*32767),0,i<4?-32767:0,32767});
        for(auto changed=s.buttons^p->buttons;changed;changed&=changed-1) {
            unsigned bit=std::countr_zero(changed);
            send({s.capture,s.token,input_kind::button,bit,int((s.buttons>>bit)&1)});
        }
        p->buttons=s.buttons;
    }
private:
    // The provider callback and a focus loss on the window thread both feed the stream. Both
    // hold `producing`; only the callback counts invalid reports.
    static void callback(gamepads &g) noexcept { g.ingest(pads::sample{}); }
    static void focus_loss(gamepads &g) noexcept { g.release_held(); }
public:
    static consteval bool check_handoff() {
        return hoshino::shared_access(^^callback, ^^focus_loss,
            {^^gamepads::live, ^^gamepads::stream, ^^gamepads::producing, ^^gamepads::invalid}, {^^gamepads::invalid});
    }
};
static_assert(gamepads<>::check_handoff());
}
