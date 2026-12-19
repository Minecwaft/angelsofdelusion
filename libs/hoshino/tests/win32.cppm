module;
#include <winsock2.h>
#include <windows.h>
#include <bcrypt.h>
export module hoshino_tests.win32;
import hoshino;
import madi;

namespace hoshino_tests::win32 {
namespace checked {}
using hoshino::win32::fails;

HRESULT echo_hresult(HRESULT value) noexcept { return value; }

UINT echo_count(UINT n) noexcept {SetLastError(ERROR_INVALID_DATA);return n;}
enum status_code : int { status_ok = 0, status_partial = 5, status_lost = -4 };
status_code echo_status(status_code s, int) noexcept { return s; }
using echo_status_fn = status_code (*)(status_code, int);
echo_status_fn echo_status_ptr = echo_status;
constexpr hoshino::win32::adapter adapters[]{
    {^^echo_count,fails::invalid_count},
    {^^::CloseHandle, fails::zero},
    {^^::CreateEventW, fails::null},
    {^^::OpenEventW, fails::null},
    {^^::CreateFileW, fails::invalid_handle},
    {^^::closesocket, fails::socket_error, ^^::WSAGetLastError},
    {^^::WSAStartup, fails::status},
    {^^::BCryptGenRandom, fails::ntstatus},
    {^^::SetThreadDescription, fails::hresult},
    {^^echo_hresult, fails::hresult},
    {^^echo_status_ptr, fails::negative},
};
consteval { hoshino::win32::inject_checked(^^checked, adapters); }
}

export namespace hoshino_tests::win32 {
[[=madi::Suite{"win32","a successful empty count differs from UINT failure"}]]
void counts() {
    auto zero=checked::echo_count(0),some=checked::echo_count(128),bad=checked::echo_count(UINT(-1));
    madi::EXPECT!(zero && !*zero && some && *some==128 && !bad && bad.error().value()==ERROR_INVALID_DATA);
}

[[=madi::Suite{"win32","negative: a function pointer returns non-negative statuses and fails on negative ones"}]]
void negative() {
    auto ok=checked::echo_status_ptr(status_ok,0),partial=checked::echo_status_ptr(status_partial,0);
    auto lost=checked::echo_status_ptr(status_lost,0);
    madi::EXPECT!(ok && *ok==status_ok && partial && *partial==status_partial);
    madi::EXPECT!(!lost && lost.error().value()==-4 && lost.error().category()==hoshino::win32::status_category());
}

[[=madi::Suite{"win32", "zero: FALSE reports GetLastError"}]] void zero() {
    auto r = checked::CloseHandle(nullptr);
    madi::EXPECT!(!r && r.error().value() == ERROR_INVALID_HANDLE);
}

[[=madi::Suite{"win32", "null: success returns the handle, failure GetLastError"}]] void null() {
    auto event = checked::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    madi::EXPECT!(event.has_value() && *event != nullptr);
    if (event)
        (void)checked::CloseHandle(*event);
    auto missing = checked::OpenEventW(EVENT_ALL_ACCESS, FALSE, L"hoshino-tests-no-such-event-8f3a");
    madi::EXPECT!(!missing && missing.error().value() == ERROR_FILE_NOT_FOUND);
}

[[=madi::Suite{"win32", "invalid_handle: INVALID_HANDLE_VALUE reports GetLastError"}]] void invalid_handle() {
    auto file = checked::CreateFileW(L"Z:\\hoshino-tests\\no\\such\\dir\\file.bin", GENERIC_READ, 0, nullptr,
                                     OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    madi::EXPECT!(!file && file.error().value() != 0);
}

[[=madi::Suite{"win32", "socket_error and status use the codes Winsock reports"}]] void winsock() {
    // Before WSAStartup every socket call fails with WSANOTINITIALISED through WSAGetLastError.
    auto early = checked::closesocket(INVALID_SOCKET);
    madi::EXPECT!(!early && early.error().value() == WSANOTINITIALISED);
    WSADATA data{};
    auto started = checked::WSAStartup(MAKEWORD(2, 2), &data);
    madi::EXPECT!(started.has_value());
    auto bad = checked::closesocket(INVALID_SOCKET);
    madi::EXPECT!(!bad && bad.error().value() == WSAENOTSOCK);
    if (started)
        WSACleanup();
}

[[=madi::Suite{"win32", "ntstatus: a negative status is the error"}]] void ntstatus() {
    unsigned char bytes[8]{};
    auto ok = checked::BCryptGenRandom(nullptr, bytes, sizeof bytes, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    madi::EXPECT!(ok.has_value());
    auto bad = checked::BCryptGenRandom(nullptr, bytes, sizeof bytes, 0);
    madi::EXPECT!(!bad && bad.error().value() < 0);
}

[[=madi::Suite{"win32", "hresult: FACILITY_WIN32 reports its Win32 code, others the raw value"}]] void hresult() {
    madi::EXPECT!(checked::echo_hresult(S_OK).has_value());
    auto win32 = checked::echo_hresult(HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED));
    madi::EXPECT!(!win32 && win32.error().value() == ERROR_ACCESS_DENIED);
    // An invalid thread handle comes back as HRESULT_FROM_NT(STATUS_INVALID_HANDLE).
    auto nt = checked::SetThreadDescription(nullptr, L"hoshino");
    madi::EXPECT!(!nt && nt.error().value() == static_cast<int>(0xD0000008u));
}
[[=madi::Suite{"win32", "COM enumeration accepts an existing STA and MTA services require their own"}]] void apartments() {
    constexpr long ok = 0, already = 1, changed_mode = long(0x80010106u), denied = long(0x80070005u);
    madi::EXPECT!(hoshino::win32::com_usable(ok, false) && hoshino::win32::com_usable(already, false));
    madi::EXPECT!(hoshino::win32::com_usable(changed_mode, true) && !hoshino::win32::com_usable(changed_mode, false));
    madi::EXPECT!(!hoshino::win32::com_usable(denied, true) && !hoshino::win32::com_usable(denied, false));
}
}
