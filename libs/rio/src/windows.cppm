module;
#define NOMINMAX
#include <windows.h>
// mmdeviceapi defines the engine-format property key when INITGUID is set.
#include <initguid.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <avrt.h>
#include <ks.h>
#include <ksmedia.h>
export module rio.windows;
import std.effects.win32;
import std;
import hoshino;
import rio;
namespace rio::win {
using hoshino::win32::fails;
constexpr hoshino::win32::adapter adapters[] = {
                                                {^^::AvSetMmThreadCharacteristicsW},
                                                {^^::AvRevertMmThreadCharacteristics}};
namespace checked {}
consteval {
    hoshino::win32::inject_checked(^^checked, adapters);
}
inline failure system_error(std::error_code ec) { return {error::device, ec.value(), "Win32"}; }
// COM references and the multithreaded apartment are hoshino's (:platform).
template <class T> using com = hoshino::win32::com_ptr<T>;
using apartment = hoshino::win32::com_apartment;
result<void> check(HRESULT hr, std::string_view where) {
    if (SUCCEEDED(hr))
        return {};
    const auto reason = match (hr) -> error {
        case AUDCLNT_E_DEVICE_IN_USE => error::busy;
        case AUDCLNT_E_UNSUPPORTED_FORMAT => error::format;
        case AUDCLNT_E_DEVICE_INVALIDATED => error::reset;
        case _ => error::device;
    };
    return fail(reason, hr, where);
}
result<hoshino::win32::owned_handle> open_event() {
    return hoshino::win32::make_event() ?? system_error;
}
result<void> create(com<IMMDeviceEnumerator> &api) {
    return check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                  __uuidof(IMMDeviceEnumerator), api.put_void()),
                 "enumerator");
}
result<device_info> identify(IMMDevice *device) {
    LPWSTR id = nullptr;
    check(device->GetId(&id), "GetId")??;
    defer { CoTaskMemFree(id); };
    device_info out;
    out.id = id;
    com<IPropertyStore> properties;
    check(device->OpenPropertyStore(STGM_READ, properties.put()), "properties")??;
    PROPVARIANT value{};
    defer { (void)PropVariantClear(&value); };
    check(properties->GetValue(PKEY_Device_FriendlyName, &value), "friendly name")??;
    if (value.vt == VT_LPWSTR && value.pwszVal)
        out.name = value.pwszVal;
    return out;
}
WAVEFORMATEXTENSIBLE wave(format f) {
    WAVEFORMATEXTENSIBLE w{};
    auto &h = w.Format;
    h.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    h.nChannels = 2;
    h.nSamplesPerSec = rate;
    h.nBlockAlign = WORD(width(f) * 2);
    h.nAvgBytesPerSec = rate * h.nBlockAlign;
    h.wBitsPerSample = WORD(width(f) * 8);
    h.cbSize = sizeof(w) - sizeof(h);
    w.Samples.wValidBitsPerSample = f == format::s24_in_32 ? 24 : h.wBitsPerSample;
    w.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    w.SubFormat = f == format::f32 ? KSDATAFORMAT_SUBTYPE_IEEE_FLOAT : KSDATAFORMAT_SUBTYPE_PCM;
    return w;
}
result<void> activate(IMMDevice *endpoint, com<IAudioClient> &client) {
    client.reset();
    return check(endpoint->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER, nullptr, client.put_void()),
                 "Activate");
}
template <class V3 = IAudioClient3, class Endpoint, class Client>
result<void> prepare(Endpoint *endpoint, com<Client> &client, const device_config &cfg, device_info &info) {
    activate(endpoint, client)??;
    REFERENCE_TIME normal{}, minimum{};
    check(client->GetDevicePeriod(&normal, &minimum), "period")??;
    auto w = wave(format::f32);
    auto mode = cfg.selected == backend::wasapi_exclusive ? AUDCLNT_SHAREMODE_EXCLUSIVE : AUDCLNT_SHAREMODE_SHARED;
    DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
    unsigned frames = cfg.buffer_frames;
    if (frames > 65536)
        return fail(error::period);
    if (mode == AUDCLNT_SHAREMODE_EXCLUSIVE) {
        bool found = false;
        for (auto f : {format::f32, format::s24_in_32, format::s32, format::s24, format::s16}) {
            w = wave(f);
            auto hr = client->IsFormatSupported(mode, &w.Format, nullptr);
            if (hr == S_OK) {
                info.encoding = f;
                found = true;
                break;
            }
            if (hr != AUDCLNT_E_UNSUPPORTED_FORMAT)
                check(hr, "IsFormatSupported")??;
        }
        if (!found)
            return fail(error::format);
        auto duration = [&] { return REFERENCE_TIME((10000000ull * frames + rate / 2) / rate); };
        auto period = frames ? duration() : minimum;
        if (period < minimum)
            return fail(error::period);
        auto hr = client->Initialize(mode, flags, period, period, &w.Format, nullptr);
        if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
            check(client->GetBufferSize(&frames), "alignment")??;
            if (!frames || frames > 65536)
                return fail(error::period);
            activate(endpoint, client)??;
            hr = client->Initialize(mode, flags, duration(), duration(), &w.Format, nullptr);
        }
        check(hr, "exclusive initialize")??;
    } else {
        // Shared mode always renders the exact float format; conversion is left to Windows.
        info.encoding = format::f32;
        WAVEFORMATEX *closest = nullptr;
        auto exact = client->IsFormatSupported(mode, &w.Format, &closest);
        CoTaskMemFree(closest);
        if (FAILED(exact) && exact != AUDCLNT_E_UNSUPPORTED_FORMAT)
            check(exact, "shared format")??;
        info.conversion = exact != S_OK;
        bool ready = false;
        com<V3> v3;
        if (!info.conversion && SUCCEEDED(client->QueryInterface(__uuidof(IAudioClient3), v3.put_void()))) {
            UINT32 def{}, base{}, low{}, high{};
            if (SUCCEEDED(v3->GetSharedModeEnginePeriod(&w.Format, &def, &base, &low, &high)) && base) {
                auto requested = frames ? frames : def;
                if (requested < low || requested > high || requested % base)
                    return fail(error::period);
                auto hr = v3->InitializeSharedAudioStream(flags, requested, &w.Format, nullptr);
                if (SUCCEEDED(hr)) {
                    info.period = requested;
                    ready = true;
                } else if (frames)
                    return check(hr, "shared initialize");
                else {
                    v3.reset();
                    activate(endpoint, client)??;
                }
            }
        }
        if (!ready) {
            if (frames)
                return fail(error::period);
            if (info.conversion)
                flags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
            check(client->Initialize(mode, flags, 0, 0, &w.Format, nullptr), "shared initialize")??;
            info.period = unsigned((normal * rate + 5000000) / 10000000);
        }
    }
    check(client->GetBufferSize(&info.capacity), "buffer size")??;
    if (!info.capacity || info.capacity > 65536)
        return fail(error::buffer);
    if (mode == AUDCLNT_SHAREMODE_EXCLUSIVE)
        info.period = info.capacity;
    REFERENCE_TIME latency{};
    check(client->GetStreamLatency(&latency), "stream latency")??;
    if (latency < 0 || latency > 1000000000 || !info.period)
        return fail(error::period);
    info.latency_frames = unsigned((latency * rate + 5000000) / 10000000);
    return {};
}
inline constexpr auto device_in_use = AUDCLNT_E_DEVICE_IN_USE;
inline constexpr auto unsupported_format = AUDCLNT_E_UNSUPPORTED_FORMAT;
inline constexpr auto device_invalidated = AUDCLNT_E_DEVICE_INVALIDATED;
inline constexpr auto unaligned_buffer = AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED;
inline constexpr auto shared_mode = AUDCLNT_SHAREMODE_SHARED;
inline constexpr auto convert_pcm = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM;
inline constexpr auto success = S_OK;
inline constexpr auto failure_code = E_FAIL;
// Lists active render endpoints through an enumerator the caller already owns. No apartment here.
result<std::vector<device_info>> enumerate(IMMDeviceEnumerator *api) {
    com<IMMDeviceCollection> list;
    check(api->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, list.put()), "endpoints")??;
    UINT n{};
    check(list->GetCount(&n), "device count")??;
    std::vector<device_info> out;
    for (UINT i = 0; i < n; ++i) {
        com<IMMDevice> d;
        // Removal between GetCount and Item must not hide other active devices.
        if(FAILED(list->Item(i,d.put()))) continue;
        if(auto info=identify(d.get())) out.push_back(std::move(*info));
    }
    return out;
}
}
friend module rio.test;
export namespace rio::wasapi {
// Callable from MTA, STA or uninitialized threads. apartment only uninitializes what it initialized.
result<std::vector<device_info>> devices() {
    using namespace win;
    apartment init;
    if (!init.usable(true))
        return fail(error::device, init.status(), "COM");
    com<IMMDeviceEnumerator> api;
    create(api)??;
    return enumerate(api.get());
}
// Endpoint IDs are opaque. Only their content key crosses into the application.
using endpoint_key=hoshino::hash128;
inline endpoint_key identify_endpoint(std::wstring_view id) noexcept {
    return id.empty()?endpoint_key{}:hoshino::state_hash128(std::as_bytes(std::span(id)));
}
struct endpoint {
    endpoint_key key{};
    std::array<wchar_t,128> name{};
};
struct endpoints {
    std::inplace_vector<endpoint,32> list;
    endpoint_key preferred{},active{};
    static_assert(std::is_trivially_copyable_v<decltype(list)>, "endpoints cross threads through spsc");
    unsigned find(endpoint_key key) const noexcept {
        return unsigned(std::ranges::find(list,key,&endpoint::key)-list.begin());
    }
    endpoint_key route(endpoint_key fallback) const noexcept {
        return find(preferred)<list.size()?preferred:fallback;
    }
};

class notifications final : public IMMNotificationClient {
    std::atomic<ULONG> refs{1};
    HRESULT notify() noexcept {changed.store(true,std::memory_order_release);return S_OK;}
public:
    std::atomic<bool> changed{};
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void **out) override {
        if(!out) return E_POINTER;
        *out=nullptr;
        if(id!=__uuidof(IUnknown) && id!=__uuidof(IMMNotificationClient)) return E_NOINTERFACE;
        *out=static_cast<IMMNotificationClient *>(this);AddRef();return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {return ++refs;}
    ULONG STDMETHODCALLTYPE Release() override {auto n=--refs;if(!n) delete this;return n;}
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR,DWORD) override {return notify();}
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override {return notify();}
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override {return notify();}
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow,ERole role,LPCWSTR) override {
        return flow==eRender && role==eMultimedia?notify():S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR,const PROPERTYKEY key) override {
        return IsEqualPropertyKey(key,PKEY_Device_FriendlyName) || IsEqualPropertyKey(key,PKEY_AudioEngine_DeviceFormat)
            ?notify():S_OK;
    }
};
struct routing {
    spsc<endpoint_key,16> requests;
    spsc<endpoints,4> snapshots;
    // Producer coalesces a slider or wheel burst when the device is slow to open.
    endpoint_key requested{};
    void select(endpoint_key key) noexcept {
        if(requested!=key && requests.push_one(key)) requested=key;
    }
    bool read(endpoints &out) noexcept {
        bool any=false;
        while(snapshots.pop(out)) any=true;
        return any;
    }
private:
    // The application thread selects and reads; the device service drains requests and
    // publishes catalogs. Only the two queues are shared.
    static void application(routing &r) noexcept {
        r.select({});
        endpoints out;
        (void)r.read(out);
    }
    static void service(routing &r) noexcept {
        endpoint_key key{};
        while(r.requests.pop(key)) {}
        (void)r.snapshots.push_one(endpoints{});
    }
public:
    static consteval bool check_handoff() {
        return decltype(requests)::check_handoff() && decltype(snapshots)::check_handoff() &&
               hoshino::shared_access(^^application, ^^service, {^^routing::requests, ^^routing::snapshots},
                                      {^^routing::requested});
    }
};
[[=std::meta::effects::at_end]] static_assert(routing::check_handoff());
template<class Changed>
result<void> render_stream(output_device &output,const device_config &cfg,Changed changed,bool exact=false) {
    using namespace win;
    apartment init;
    if (!init.usable())
        return fail(error::device, init.status(), "COM");
    com<IMMDeviceEnumerator> api;
    create(api)??;
    com<IMMDevice> endpoint;
    if (cfg.device.empty())
        check(api->GetDefaultAudioEndpoint(eRender, eMultimedia, endpoint.put()), "default")??;
    else if(exact)
        check(api->GetDevice(cfg.device.c_str(), endpoint.put()), "GetDevice")??;
    else {
        auto list = enumerate(api.get())??;
        auto index = select_device(list, cfg.device)??;
        check(api->GetDevice(list[index].id.c_str(), endpoint.put()), "GetDevice")??;
    }
    output.info = identify(endpoint.get())??;
    auto ready = open_event()??;
    auto stop = open_event()??;
    std::stop_callback cancel(output.shutdown.get_token(), [&] { hoshino::win32::signal(stop.get()); });
    com<IAudioClient> client;
    prepare(endpoint.get(), client, cfg, output.info)??;
    check(client->SetEventHandle(ready.get()), "SetEventHandle")??;
    com<IAudioRenderClient> sink;
    check(client->GetService(__uuidof(IAudioRenderClient), sink.put_void()), "render client")??;
    BYTE *p{};
    check(sink->GetBuffer(output.info.capacity, &p), "prime")??;
    check(sink->ReleaseBuffer(output.info.capacity, AUDCLNT_BUFFERFLAGS_SILENT), "release prime")??;
    DWORD index{};
    HANDLE mm{};
    defer { if (mm) (void)checked::AvRevertMmThreadCharacteristics(mm); };
    // MMCSS is a service: where it is disabled (stripped CI images, some server SKUs) the audio
    // still plays at normal priority, reported once, rather than serve() failing outright.
    if (auto task = checked::AvSetMmThreadCharacteristicsW(L"Pro Audio", &index))
        mm = *task;
    else
        cfg.trace.on_trace({trace_kind::unprioritized, static_cast<u64>(task.error().value())});
    output.info.prioritized = mm != nullptr;
    fp_scope fp;
    output.state.store(device_state::prepared);
    check(client->Start(), "Start")??;
    output.state.store(device_state::running);
    auto service = [&]() -> result<void> {
        HANDLE handles[]{stop.get(), ready.get()};
        bool exclusive = cfg.selected == backend::wasapi_exclusive;
        unsigned idle=0;
        for (;;) {
            auto signal=WaitForMultipleObjects(2,handles,FALSE,100);
            if (signal == WAIT_OBJECT_0)
                return {};
            if(signal==WAIT_TIMEOUT) {
                if(changed(false)) return {};
                if(++idle==3) return fail(error::timeout);
                continue;
            }
            idle=0;
            if (signal != WAIT_OBJECT_0 + 1)
                return fail(error::device, GetLastError(), "event wait");
            UINT32 padding{};
            if (!exclusive)
                check(client->GetCurrentPadding(&padding), "padding")??;
            auto count = writable(output.info.capacity, padding, exclusive)??;
            if (!count)
                continue;
            check(sink->GetBuffer(count, &p), "GetBuffer")??;
            bool leaving=changed(true);
            auto rendered = output.fill(count, reinterpret_cast<std::byte *>(p),leaving);
            check(sink->ReleaseBuffer(count, rendered ? 0 : AUDCLNT_BUFFERFLAGS_SILENT), "ReleaseBuffer")
                ??;
            rendered??;
            if(leaving) return {};
        }
    };
    auto r = service();
    output.state.store(device_state::stopping);
    auto stopped = check(client->Stop(), "stop");
    if (!r)
        return r;
    return stopped;
}
result<void> serve(output_device &output,const device_config &cfg) {
    return render_stream(output,cfg,[](bool){return false;});
}

// A single thread owns activation, mixing and retirement. Never run the
// discard path concurrently with a render callback, including while stopping.
inline result<void> recover(output_device &output,routing &routes) {
    using namespace win;
    using namespace std::chrono;
    auto stop=output.shutdown.get_token();
    apartment init;
    com<IMMDeviceEnumerator> api;
    com<notifications> events;
    events=com<notifications>(new (std::nothrow) notifications);
    if(!events.get()) return fail(error::buffer, E_OUTOFMEMORY, "endpoint notifications");
    bool registered=false;
    defer { if (registered) (void)api->UnregisterEndpointNotificationCallback(events.get()); };
    endpoint_key desired{};
    unsigned retry=50;
    endpoints last{};
    bool published=false;
    auto publish=[&](const endpoints &snapshot) {
        last=snapshot;published=routes.snapshots.push_one(last);
    };
    auto changed=[&] {
        if(!published) published=routes.snapshots.push_one(last);
        return events->changed.load(std::memory_order_acquire) || routes.requests.available();
    };
    auto clock=steady_clock::now();
    auto silence=[&]() -> result<void> {
        auto now=steady_clock::now();
        auto frames=duration_cast<microseconds>(now-clock).count()*rate/1'000'000;
        // A system suspend cannot require replaying minutes of obsolete audio.
        if(frames>rate) {frames=rate;clock=now-seconds(1);}
        if(frames>0) {
            output.discard(unsigned(frames))??;
            clock+=nanoseconds(frames*1'000'000'000/rate);
        }
        return {};
    };
    while(!stop.stop_requested()) {
        events->changed.store(false,std::memory_order_release);
        while(routes.requests.pop(desired)) {}
        if(!api.get() && init.usable()) (void)create(api);
        if(api.get() && !registered && SUCCEEDED(api->RegisterEndpointNotificationCallback(events.get()))) {
            registered=true;
        }
        endpoints catalog{};catalog.preferred=desired;
        device_config cfg{};
        endpoint_key fallback{};
        if(api.get()) {
            com<IMMDevice> current;
            if(SUCCEEDED(api->GetDefaultAudioEndpoint(eRender,eMultimedia,current.put())))
                if(auto info=identify(current.get())) fallback=identify_endpoint(info->id);
            if(auto list=enumerate(api.get())) {
                for(auto &info:*list) {
                    if(catalog.list.size()==catalog.list.capacity()) break;
                    auto &item=catalog.list.emplace_back();
                    item.key=identify_endpoint(info.id);
                    auto name=info.name.empty()?std::wstring_view(L"Output"):std::wstring_view(info.name);
                    auto n=std::min(name.size(),item.name.size()-1);
                    if(n && name[n-1]>=0xd800 && name[n-1]<=0xdbff) --n;
                    std::copy_n(name.data(),n,item.name.begin());
                    if(item.key==desired) cfg.device=info.id;
                }
            }
        }
        auto key=catalog.route(fallback);
        bool try_default=!cfg.device.empty() && key!=fallback && fallback!=endpoint_key{};
        if(changed()) continue;
        bool restart=false;
        for(unsigned attempt=0;attempt<(try_default?2u:1u) && !stop.stop_requested();++attempt) {
            if(attempt) {cfg.device.clear();key=fallback;}
            output.state.store(device_state::opening);
            output.fade_in=240;
            silence()??;
            auto start=steady_clock::now();
            bool started=false;
            result<void> advanced{};
            auto stream=render_stream(output,cfg,[&](bool ready) {
                if(!ready) return changed();
                if(!started) {
                    // Activation can take longer than a movie frame. Catch up
                    // once before delivering new audio, even after cold start.
                    advanced=silence();
                    if(!advanced) return true;
                    started=true;retry=50;
                    catalog.active=identify_endpoint(output.info.id);publish(catalog);
                }
                clock=steady_clock::now();
                return changed() || ((!registered || attempt) && clock-start>seconds(2));
            },true);
            advanced??;
            if(stop.stop_requested()) break;
            if(changed() || stream) {restart=true;break;}
            if(started) break;
        }
        if(restart) continue;
        catalog.active={};publish(catalog);
        output.state.store(device_state::opening);
        auto until=steady_clock::now()+milliseconds(retry);
        retry=std::min(2000u,retry*2);
        while(!stop.stop_requested() && !changed() && steady_clock::now()<until) {
            silence()??;
            std::this_thread::sleep_for(milliseconds(4));
        }
    }
    return {};
}
}
