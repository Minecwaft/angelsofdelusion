module;
#include <windows.h>
export module nangong:display;
import std;
import std.effects.win32;
import hoshino;
import :events;

import :native;

export namespace nangong {
// External labels use centered, clipped text. Glyph rows expose native metrics
// and an inset left origin so the caller can pack ink without losing bearings.
struct glyph_metrics {
    int size;
    bool bold;
    std::span<int> advances;
    int ascent{},descent{};
    static constexpr int inset=4;
};
inline hoshino::result<void> label_atlas(std::span<const std::wstring_view> names,int width,int height,
                                std::span<std::byte> rgba,glyph_metrics *metrics=nullptr) noexcept {
    if(metrics && (metrics->size<1 || metrics->size>height || metrics->advances.size()!=names.size()))
        return failure(ERROR_INVALID_PARAMETER);
    if(names.empty() || width<1 || height<1 || names.size()>256 || width>4096 || height>256 ||
       rgba.size()!=names.size()*width*height*4) return failure(ERROR_INVALID_PARAMETER);
    HBITMAP bitmap{};
    HFONT face{};
    auto dc=native::checked::CreateCompatibleDC(nullptr)??;
    defer {
        (void)native::checked::DeleteDC(dc);
        if(face) (void)native::checked::DeleteObject(face);
        if(bitmap) (void)native::checked::DeleteObject(bitmap);
    };
    BITMAPINFO info{};
    auto &b=info.bmiHeader;b.biSize=sizeof b;b.biWidth=width;b.biHeight=-int(names.size())*height;
    b.biPlanes=1;b.biBitCount=32;b.biCompression=BI_RGB;
    void *data{};
    bitmap=native::checked::CreateDIBSection(dc,&info,DIB_RGB_COLORS,&data,nullptr,0)??;
    native::checked::SelectObject(dc,bitmap)??;
    std::memset(data,0,rgba.size());
    LOGFONTW font{};font.lfHeight=metrics?metrics->size:-height*2/3;
    font.lfWeight=metrics?FW_NORMAL:FW_SEMIBOLD;
    font.lfQuality=ANTIALIASED_QUALITY;font.lfCharSet=DEFAULT_CHARSET;
    if(metrics && metrics->bold) std::ranges::copy(L"Segoe UI Semibold",font.lfFaceName);
    else std::ranges::copy(L"Segoe UI",font.lfFaceName);
    face=native::checked::CreateFontIndirectW(&font)??;
    native::checked::SelectObject(dc,face)??;
    native::checked::SetTextColor(dc,RGB(255,255,255))??;
    if(!SetBkMode(dc,TRANSPARENT)) return failure();
    if(metrics) {
        TEXTMETRICW line{};
        native::checked::GetTextMetricsW(dc,&line)??;
        metrics->ascent=line.tmAscent;metrics->descent=line.tmDescent;
    }
    int y=0;
    for(auto name:names) {
        RECT box{0,y,width,y+height};
        if(metrics) {
            SIZE size{};
            native::checked::GetTextExtentPoint32W(dc,name.data(),int(name.size()),&size)??;
            metrics->advances[y/height]=size.cx;
            box.left=glyph_metrics::inset;
        }
        if(!name.empty()) native::checked::DrawTextW(dc,name.data(),int(name.size()),&box,
            DT_SINGLELINE|DT_NOPREFIX|(metrics?DT_LEFT:DT_CENTER|DT_VCENTER|DT_END_ELLIPSIS))??;
        y+=height;
    }
    native::checked::GdiFlush()??;
    for(std::size_t i=0;i<rgba.size();i+=4) {
        rgba[i]=rgba[i+1]=rgba[i+2]=std::byte{255};
        rgba[i+3]=static_cast<std::byte *>(data)[i+1];
    }
    return {};
}
struct display {
    constexpr bool operator==(const display &) const noexcept = default;
    std::array<wchar_t,32> name{};
    int x{},y{},width{},height{};
    unsigned hz{};
    bool hdr_known{},hdr_supported{},hdr_active{};
};
inline hoshino::result<unsigned> displays(std::span<display> out) noexcept {
    unsigned count=0;
    DISPLAY_DEVICEW d{sizeof d};
    for(unsigned i=0;EnumDisplayDevicesW(nullptr,i,&d,0);++i) {
        if(!(d.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
        if(count==out.size()) return failure(ERROR_INSUFFICIENT_BUFFER);
        DEVMODEW m{};m.dmSize=sizeof m;
        hoshino::win32::enum_display_settings(d.DeviceName,&m)??;
        auto& v=out[count++];
        std::copy_n(d.DeviceName,32,v.name.begin());
        v.x=m.dmPosition.x;v.y=m.dmPosition.y;v.width=m.dmPelsWidth;v.height=m.dmPelsHeight;v.hz=m.dmDisplayFrequency;
    }
    std::array<DISPLAYCONFIG_PATH_INFO,64> paths{};
    std::array<DISPLAYCONFIG_MODE_INFO,192> modes{};
    UINT32 np=paths.size(),nm=modes.size();
    if(QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,&np,paths.data(),&nm,modes.data(),nullptr)==ERROR_SUCCESS) {
        for(auto& path:std::span{paths}.first(np)) {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
            source.header={DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,sizeof(source),path.sourceInfo.adapterId,path.sourceInfo.id};
            DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 info{};
            info.header={DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2,sizeof(info),path.targetInfo.adapterId,path.targetInfo.id};
            if(DisplayConfigGetDeviceInfo(&source.header) || DisplayConfigGetDeviceInfo(&info.header)) continue;
            for(auto& d:out.first(count)) if(std::wstring_view(d.name.data())==source.viewGdiDeviceName) {
                d.hdr_known=true;d.hdr_supported=info.highDynamicRangeSupported;
                d.hdr_active=info.activeColorMode==DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
            }
        }
    }
    return count;
}
}
