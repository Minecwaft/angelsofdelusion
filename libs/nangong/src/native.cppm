module;
#include <windows.h>
export module nangong:native;
import std;
import std.effects.win32;
import hoshino;

namespace nangong::native {
namespace checked {}
using hoshino::win32::fails;
constexpr hoshino::win32::adapter calls[]{
    {^^::CreateCompatibleDC},
    {^^::DeleteDC},
    {^^::CreateDIBSection},
    {^^::DeleteObject},
    {^^::CreateFontIndirectW},
    {^^::SelectObject},
    {^^::DrawTextW, hoshino::win32::fails::zero},
    {^^::SetTextColor, hoshino::win32::fails::invalid_count},
    {^^::GdiFlush},
    {^^::GetTextMetricsW},
    {^^::GetTextExtentPoint32W},
    {^^::SetThreadDpiAwarenessContext},
    {^^::CreateWindowExW},
    {^^::DestroyWindow},
    {^^::SetWindowPos},
    {^^::ClipCursor},
    {^^::OpenClipboard},
    {^^::EmptyClipboard},
    {^^::SetClipboardData},
    {^^::GetClipboardData},
    {^^::GlobalLock},
    {^^::GetClientRect},
    {^^::CreateFileW, fails::invalid_handle},
    {^^::GetRawInputBuffer, fails::invalid_count},
    {^^::GetRawInputData, fails::invalid_count},
    {^^::GetRawInputDeviceList, fails::invalid_count},
    {^^::GetRawInputDeviceInfoW, fails::invalid_count},
    {^^::RegisterRawInputDevices},
};
consteval { hoshino::win32::inject_checked(^^checked,calls); }
}
