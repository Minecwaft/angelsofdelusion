module;
// winsock2.h must precede windows.h (which would otherwise pull in the old winsock.h).
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <windows.h>
#include <bcrypt.h>
#include <iphlpapi.h>
// Absent from MinGW's headers (Windows SDK mswsock.h value).
#ifndef SIO_GET_MULTIPLE_EXTENSION_FUNCTION_POINTER
#define SIO_GET_MULTIPLE_EXTENSION_FUNCTION_POINTER _WSAIORW(IOC_WS2, 36)
#endif
#ifndef UDP_SEND_MSG_SIZE
#define UDP_SEND_MSG_SIZE 2
#endif
module sunna:win32;
import std.effects.win32;
import std;
import hoshino;
import :api;
import :wire;
import :address;
import :transport;
import :rio;

// SDK pointer directions come from the declarations. Account separately
// for ambient Winsock state, OS resources and calls that can wait.
consteval {
    namespace e = std::meta::effects;
    using C = std::meta::effect_class;
    constexpr auto net = C::io | C::blocking | C::nondeterministic | C::static_write;
    e::model_from_signature(^^::GetUnicastIpAddressTable, e::performs{net | C::allocate});
    e::model_from_signature(^^::FreeMibTable, e::performs{C::deallocate});
    e::model_from_signature(^^::GetAddrInfoW, e::performs{net | C::allocate});
    e::model_from_signature(^^::FreeAddrInfoW, e::performs{C::deallocate});
    e::model_from_signature(^^::socket, e::performs{net | C::allocate});
    e::model_from_signature(^^::connect, e::performs{net});
    e::model_from_signature(^^::getsockname, e::performs{net});
    e::model_from_signature(^^::closesocket, e::performs{net | C::deallocate});
    e::model_from_signature(^^::WSAGetLastError, e::performs{C::static_read});
    e::model_from_signature(^^::BCryptGenRandom, e::performs{C::io | C::nondeterministic});
}

namespace sunna::win32 {
using hoshino::result;

using hoshino::win32::last_error;

// Each call that reports failure through its return value is listed with its convention;
// hoshino generates a hoshino::result-returning wrapper of the same name in `checked`.
using hoshino::win32::fails;
constexpr hoshino::win32::adapter adapters[]{
    {^^::BCryptGenRandom, fails::ntstatus},
    {^^::BCryptGenerateKeyPair, fails::ntstatus},
    {^^::BCryptFinalizeKeyPair, fails::ntstatus},
    {^^::BCryptExportKey, fails::ntstatus},
    {^^::BCryptImportKeyPair, fails::ntstatus},
    {^^::BCryptSecretAgreement, fails::ntstatus},
    {^^::BCryptDeriveKey, fails::ntstatus},
    {^^::BCryptGenerateSymmetricKey, fails::ntstatus},
    {^^::BCryptEncrypt, fails::ntstatus},
    {^^::GetUnicastIpAddressTable, fails::status},
    {^^::WSAStartup, fails::status},
    {^^::WSAIoctl, fails::socket_error, ^^::WSAGetLastError},
    {^^::setsockopt, fails::socket_error, ^^::WSAGetLastError},
    {^^::bind, fails::socket_error, ^^::WSAGetLastError},
    {^^::connect, fails::socket_error, ^^::WSAGetLastError},
    {^^::GetAddrInfoW, fails::status},
    {^^::getsockname, fails::socket_error, ^^::WSAGetLastError},
};
namespace checked {}
consteval { hoshino::win32::inject_checked(^^checked, adapters); }

// Cold-path address choice for an invitation. Prefer global unicast over local-only IPv6.
inline result<address> local_ipv6(std::uint16_t port) noexcept {
    MIB_UNICASTIPADDRESS_TABLE *table{};
    checked::GetUnicastIpAddressTable(AF_INET6,&table)??;
    defer { FreeMibTable(table); };
    auto best=address::any_v6(port);
    for(unsigned i=0;i<table->NumEntries;++i) {
        auto &row=table->Table[i];
        if(row.SkipAsSource || row.DadState!=IpDadStatePreferred) continue;
        auto a=address::any_v6(port);
        std::memcpy(a.ip.data(),&row.Address.Ipv6.sin6_addr,16);
        if((a.ip[0]&0xe0)==0x20) {best=a;break;}
        if((a.ip[0]&0xfe)==0xfc) best=a;
    }
    if(!best.ip[0]) return std::unexpected(std::make_error_code(std::errc::address_not_available));
    return best;
}
inline result<void> random_bytes(std::span<std::byte> out) noexcept {
    // BCryptGenRandom takes a ULONG length; handshake material is far below that.
    return checked::BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(out.data()), static_cast<ULONG>(out.size()),
                                    BCRYPT_USE_SYSTEM_PREFERRED_RNG);
}

// BCryptDestroy* only fail for an invalid handle, which the owners below never pass.
struct key_release {
    void operator()(void *k) const noexcept { (void)BCryptDestroyKey(static_cast<BCRYPT_KEY_HANDLE>(k)); }
};
struct secret_release {
    void operator()(void *k) const noexcept { (void)BCryptDestroySecret(static_cast<BCRYPT_SECRET_HANDLE>(k)); }
};
using owned_key = std::unique_ptr<void, key_release>;
using owned_secret = std::unique_ptr<void, secret_release>;

inline constexpr std::size_t p256 = 32; // coordinate and scalar bytes

// ECC blobs are BCRYPT_ECCKEY_BLOB {magic, cbKey} followed by X, Y (and d), big-endian.
template <std::size_t N> struct ecc_blob {
    BCRYPT_ECCKEY_BLOB head;
    std::array<std::byte, N> body;
};

inline result<owned_key> generate_p256() noexcept {
    BCRYPT_KEY_HANDLE k = nullptr;
    checked::BCryptGenerateKeyPair(BCRYPT_ECDH_P256_ALG_HANDLE, &k, 256, 0)??;
    owned_key owned{k};
    checked::BCryptFinalizeKeyPair(k, 0)??;
    return owned;
}
template <std::size_t N>
inline result<void> export_p256(void *key, const wchar_t *type, std::array<std::byte, N> &out) noexcept {
    ecc_blob<N> blob{};
    ULONG written = 0;
    checked::BCryptExportKey(static_cast<BCRYPT_KEY_HANDLE>(key), nullptr, type, reinterpret_cast<PUCHAR>(&blob),
                                          sizeof blob, &written, 0)??;
    if (written != sizeof blob || blob.head.cbKey != p256)
        return std::unexpected(std::error_code(ERROR_INVALID_DATA, std::system_category()));
    out = blob.body;
    return {};
}
template <std::size_t N>
inline result<owned_key> import_p256(const wchar_t *type, ULONG magic, const std::array<std::byte, N> &body) noexcept {
    ecc_blob<N> blob{{magic, static_cast<ULONG>(p256)}, body};
    BCRYPT_KEY_HANDLE k = nullptr;
    // Without BCRYPT_NO_KEY_VALIDATION, CNG checks that the point is on the curve.
    checked::BCryptImportKeyPair(BCRYPT_ECDH_P256_ALG_HANDLE, nullptr, type, &k, reinterpret_cast<PUCHAR>(&blob),
                                              sizeof blob, 0)??;
    return owned_key{k};
}
// Named forms, so callers outside this unit need none of the BCRYPT_* macros.
inline result<void> export_public(void *key, std::array<std::byte, 64> &out) noexcept {
    return export_p256(key, BCRYPT_ECCPUBLIC_BLOB, out);
}
inline result<void> export_private(void *key, std::array<std::byte, 96> &out) noexcept {
    return export_p256(key, BCRYPT_ECCPRIVATE_BLOB, out);
}
inline result<owned_key> import_public(const std::array<std::byte, 64> &body) noexcept {
    return import_p256(BCRYPT_ECCPUBLIC_BLOB, BCRYPT_ECDH_PUBLIC_P256_MAGIC, body);
}
inline result<owned_key> import_private(const std::array<std::byte, 96> &body) noexcept {
    return import_p256(BCRYPT_ECCPRIVATE_BLOB, BCRYPT_ECDH_PRIVATE_P256_MAGIC, body);
}
inline result<std::array<std::byte, 32>> agree_p256(void *mine, void *theirs) noexcept {
    BCRYPT_SECRET_HANDLE sec = nullptr;
    checked::BCryptSecretAgreement(static_cast<BCRYPT_KEY_HANDLE>(mine), static_cast<BCRYPT_KEY_HANDLE>(theirs),
                                                &sec, 0)??;
    owned_secret owned{sec};
    std::array<std::byte, 32> out{};
    ULONG written = 0;
    // BCRYPT_KDF_RAW_SECRET (Windows 10+) returns the shared x coordinate little-endian.
    checked::BCryptDeriveKey(sec, BCRYPT_KDF_RAW_SECRET, nullptr, reinterpret_cast<PUCHAR>(out.data()),
                                          static_cast<ULONG>(out.size()), &written, 0)??;
    if (written != out.size())
        return std::unexpected(std::error_code(ERROR_INVALID_DATA, std::system_category()));
    std::ranges::reverse(out);
    return out;
}
inline result<void> aes_gcm_seal(std::span<const std::byte, 16> key, std::span<const std::byte, 12> iv,
                                 std::span<const std::byte> aad, std::span<const std::byte> plain, std::span<std::byte> out,
                                 std::span<std::byte, 16> tag) noexcept {
    BCRYPT_KEY_HANDLE k = nullptr;
    checked::BCryptGenerateSymmetricKey(BCRYPT_AES_GCM_ALG_HANDLE, &k, nullptr, 0,
                                                     reinterpret_cast<PUCHAR>(const_cast<std::byte *>(key.data())), 16, 0)??;
    owned_key owned{k};
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = reinterpret_cast<PUCHAR>(const_cast<std::byte *>(iv.data()));
    info.cbNonce = 12;
    info.pbAuthData = reinterpret_cast<PUCHAR>(const_cast<std::byte *>(aad.data()));
    info.cbAuthData = static_cast<ULONG>(aad.size());
    info.pbTag = reinterpret_cast<PUCHAR>(tag.data());
    info.cbTag = 16;
    ULONG written = 0;
    return checked::BCryptEncrypt(k, reinterpret_cast<PUCHAR>(const_cast<std::byte *>(plain.data())),
                                  static_cast<ULONG>(plain.size()), &info, nullptr, 0, reinterpret_cast<PUCHAR>(out.data()),
                                  static_cast<ULONG>(out.size()), &written, 0);
}

struct RIO_BUFFERID_t;
struct RIO_CQ_t;
struct RIO_RQ_t;
using RIO_BUFFERID = RIO_BUFFERID_t *;
using RIO_CQ = RIO_CQ_t *;
using RIO_RQ = RIO_RQ_t *;
struct RIO_BUF {
    RIO_BUFFERID BufferId;
    ULONG Offset;
    ULONG Length;
};
struct RIORESULT {
    LONG Status;
    ULONG BytesTransferred;
    ULONGLONG SocketContext;
    ULONGLONG RequestContext;
};
inline constexpr DWORD rio_msg_defer = 0x2;
inline constexpr DWORD rio_msg_commit_only = 0x8;
inline constexpr ULONG rio_corrupt_cq = 0xFFFFFFFFu;
inline RIO_BUFFERID rio_invalid_bufferid() noexcept { return reinterpret_cast<RIO_BUFFERID>(ULONG_PTR{0xFFFFFFFFu}); }
struct RIO_EXTENSION_FUNCTION_TABLE {
    DWORD cbSize;
    BOOL(WINAPI *RIOReceive)(RIO_RQ, RIO_BUF *, ULONG, DWORD, PVOID);
    int(WINAPI *RIOReceiveEx)(RIO_RQ, RIO_BUF *, ULONG, RIO_BUF *, RIO_BUF *, RIO_BUF *, RIO_BUF *, DWORD, PVOID);
    BOOL(WINAPI *RIOSend)(RIO_RQ, RIO_BUF *, ULONG, DWORD, PVOID);
    BOOL(WINAPI *RIOSendEx)(RIO_RQ, RIO_BUF *, ULONG, RIO_BUF *, RIO_BUF *, RIO_BUF *, RIO_BUF *, DWORD, PVOID);
    void(WINAPI *RIOCloseCompletionQueue)(RIO_CQ);
    RIO_CQ(WINAPI *RIOCreateCompletionQueue)(DWORD, PVOID);
    RIO_RQ(WINAPI *RIOCreateRequestQueue)(SOCKET, ULONG, ULONG, ULONG, ULONG, RIO_CQ, RIO_CQ, PVOID);
    ULONG(WINAPI *RIODequeueCompletion)(RIO_CQ, RIORESULT *, ULONG);
    void(WINAPI *RIODeregisterBuffer)(RIO_BUFFERID);
    int(WINAPI *RIONotify)(RIO_CQ);
    RIO_BUFFERID(WINAPI *RIORegisterBuffer)(PCHAR, DWORD);
    BOOL(WINAPI *RIOResizeCompletionQueue)(RIO_CQ, DWORD);
    BOOL(WINAPI *RIOResizeRequestQueue)(RIO_RQ, DWORD, DWORD);
};
inline constexpr GUID wsaid_multiple_rio = {0x8509e081u, 0x96ddu, 0x4005u, {0xb1, 0x65, 0x9e, 0x2e, 0xe8, 0xc7, 0x9e, 0x3f}};

inline std::error_code wsa_error() noexcept { return {::WSAGetLastError(), std::system_category()}; }
// Bind failures that mean "this address", not "this machine": error::address_unavailable.
inline bool is_address_error(const std::error_code &e) noexcept {
    return e.value() == WSAEADDRINUSE || e.value() == WSAEADDRNOTAVAIL || e.value() == WSAEACCES;
}

// address keeps the port in host order and IPv4 in the first four bytes.
inline int to_sockaddr(const address &a, SOCKADDR_INET &sa) noexcept {
    sa = {};
    if (a.family == address_family::ipv6) {
        sa.Ipv6.sin6_family = AF_INET6;
        sa.Ipv6.sin6_port = std::byteswap(a.port);
        std::memcpy(&sa.Ipv6.sin6_addr, a.ip.data(), 16);
        return sizeof(sockaddr_in6);
    }
    sa.Ipv4.sin_family = AF_INET;
    sa.Ipv4.sin_port = std::byteswap(a.port);
    std::memcpy(&sa.Ipv4.sin_addr, a.ip.data(), 4);
    return sizeof(sockaddr_in);
}
inline address from_sockaddr(const SOCKADDR_INET &sa) noexcept {
    address a;
    if (sa.si_family == AF_INET6) {
        a.family = address_family::ipv6;
        a.port = std::byteswap(sa.Ipv6.sin6_port);
        std::memcpy(a.ip.data(), &sa.Ipv6.sin6_addr, 16);
    } else {
        a.family = address_family::ipv4;
        a.port = std::byteswap(sa.Ipv4.sin_port);
        std::memcpy(a.ip.data(), &sa.Ipv4.sin_addr, 4);
    }
    return a;
}

inline result<address> resolve(const wchar_t *name,std::uint16_t port) noexcept {
    ADDRINFOW hints{},*list{};
    hints.ai_family=AF_INET;hints.ai_socktype=SOCK_DGRAM;hints.ai_protocol=IPPROTO_UDP;
    checked::GetAddrInfoW(name,nullptr,&hints,&list)??;
    if(!list) return std::unexpected(std::make_error_code(std::errc::address_not_available));
    defer { FreeAddrInfoW(list); };
    SOCKADDR_INET sa{};
    std::memcpy(&sa.Ipv4,list->ai_addr,sizeof sa.Ipv4);
    auto a=from_sockaddr(sa);a.port=port;return a;
}
inline address route_source(address destination,std::uint16_t port) noexcept {
    if(destination.family!=address_family::ipv4 || !port) return {};
    auto probe=::socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
    if(probe==INVALID_SOCKET) return {};
    defer { (void)::closesocket(probe); };
    SOCKADDR_INET sa{};
    int size=to_sockaddr(destination,sa);
    address local{};
    if(checked::connect(probe,reinterpret_cast<const sockaddr*>(&sa),size) &&
       checked::getsockname(probe,reinterpret_cast<sockaddr*>(&sa),&size)) {
        local=from_sockaddr(sa);local.port=port;
    }
    return local;
}

class rio_socket {
public:
    // Each slot: the datagram (up to proto::path_mtu) then the peer's SOCKADDR_INET, padded to
    // a cache-line multiple.
    static constexpr std::size_t addr_offset = proto::path_mtu;
    static constexpr std::size_t stride = (proto::path_mtu + sizeof(SOCKADDR_INET) + 63) & ~std::size_t{63};
    // Bulk buffers: up to 48 segments (58,752 bytes, under UDP's 65,507), the address at the end.
    static constexpr std::size_t bulk_bytes = 64 * 1024;
    static constexpr std::size_t bulk_addr_offset = bulk_bytes - 64;
    static constexpr std::uint32_t bulk_buffers = 8;
    static constexpr std::uint32_t max_segments = 48;
    static constexpr std::uint64_t bulk_tag = std::uint64_t{1} << 32; // in RequestContext

    rio_socket() = default;
    rio_socket(const rio_socket &) = delete;
    rio_socket &operator=(const rio_socket &) = delete;
    ~rio_socket() { close(); }

    result<void> open(const rio_config &c) noexcept {
        // Allocate all bookkeeping before acquiring any OS resources.
        results_ = decltype(results_)::open(std::max(c.receive_slots,c.send_slots + bulk_buffers))??;
        views_ = decltype(views_)::open(c.receive_slots)??;
        taken_ = decltype(taken_)::open(c.receive_slots)??;
        free_ = decltype(free_)::open(c.send_slots)??;
        WSADATA data{};
        checked::WSAStartup(MAKEWORD(2, 2), &data)??;
        wsa_ = true;
        const int family = c.bind.family == address_family::ipv6 ? AF_INET6 : AF_INET;
        sock_ = ::WSASocketW(family, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0, WSA_FLAG_REGISTERED_IO);
        if (sock_ == INVALID_SOCKET)
            return std::unexpected(wsa_error());
        // Without this, an ICMP port-unreachable makes the next receive fail with WSAECONNRESET.
        BOOL reset = FALSE;
        DWORD bytes = 0;
        checked::WSAIoctl(sock_, SIO_UDP_CONNRESET, &reset, sizeof reset, nullptr, 0, &bytes, nullptr, nullptr)??;
        const int buffer = static_cast<int>(c.socket_buffer_bytes);
        checked::setsockopt(sock_, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char *>(&buffer), sizeof buffer)??;
        checked::setsockopt(sock_, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char *>(&buffer), sizeof buffer)??;
        // Datagrams never fragment: the protocol keeps them within proto::path_mtu.
        const DWORD dont_fragment = 1;
        if (auto r = family == AF_INET
                         ? checked::setsockopt(sock_, IPPROTO_IP, IP_DONTFRAGMENT, reinterpret_cast<const char *>(&dont_fragment),
                                               sizeof dont_fragment)
                         : checked::setsockopt(sock_, IPPROTO_IPV6, IPV6_DONTFRAG, reinterpret_cast<const char *>(&dont_fragment),
                                               sizeof dont_fragment);
            !r)
            return r;
        SOCKADDR_INET sa;
        const int length = to_sockaddr(c.bind, sa);
        checked::bind(sock_, reinterpret_cast<const sockaddr *>(&sa), length)??;
        int bound_length = sizeof sa;
        checked::getsockname(sock_, reinterpret_cast<sockaddr *>(&sa), &bound_length)??;
        local_ = from_sockaddr(sa);

        GUID id = wsaid_multiple_rio;
        rio_.cbSize = sizeof rio_;
        if (auto r = checked::WSAIoctl(sock_, SIO_GET_MULTIPLE_EXTENSION_FUNCTION_POINTER, &id, sizeof id, &rio_, sizeof rio_,
                                       &bytes, nullptr, nullptr);
            !r)
            return r;

        rx_slots_ = c.receive_slots;
        tx_slots_ = c.send_slots;
        bulk_base_ = std::size_t{rx_slots_ + tx_slots_} * stride;
        allocate(bulk_base_ + std::size_t{bulk_buffers} * bulk_bytes, c.large_pages)??;
        buffer_ = rio_.RIORegisterBuffer(static_cast<PCHAR>(memory_), static_cast<DWORD>(memory_bytes_));
        if (buffer_ == rio_invalid_bufferid())
            return std::unexpected(wsa_error());
        rx_cq_ = rio_.RIOCreateCompletionQueue(rx_slots_, nullptr); // polled: no notification
        if (rx_cq_ == nullptr)
            return std::unexpected(wsa_error());
        tx_cq_ = rio_.RIOCreateCompletionQueue(tx_slots_ + bulk_buffers, nullptr);
        if (tx_cq_ == nullptr)
            return std::unexpected(wsa_error());
        rq_ = rio_.RIOCreateRequestQueue(sock_, rx_slots_, 1, tx_slots_ + bulk_buffers, 1, rx_cq_, tx_cq_, nullptr);
        if (rq_ == nullptr)
            return std::unexpected(wsa_error());

        for (std::uint32_t i = 0; i < tx_slots_; ++i)
            free_[i] = tx_slots_ - 1 - i;
        free_count_ = tx_slots_;
        for (std::uint32_t i = 0; i < bulk_buffers; ++i)
            bulk_free_[i] = bulk_buffers - 1 - i;
        bulk_free_count_ = bulk_buffers;
        for (std::uint32_t i = 0; i < rx_slots_; ++i)
            taken_[i] = i;
        taken_count_ = rx_slots_;
        return repost();
    }

    address local() const noexcept { return local_; }
    const rio_stats &stats() const noexcept { return stats_; }

    // Queues a deferred send; false when every send slot is in flight.
    result<bool> post(const address &to, std::span<const std::byte> head, std::span<const std::byte> body) noexcept {
        const std::size_t size = head.size() + body.size();
        if (run_.open) {
            // Joins the run: same destination, and full-size (or smaller, which ends the run).
            if (run_.to == to && run_.count < max_segments && size <= run_.segment) {
                append(head, body);
                if (size < run_.segment)
                    return close_run().transform([] { return true; });
                return true;
            }
            close_run()??;
        }
        if ((size == proto::datagram_budget || size == proto::max_datagram) && segmenting_ && bulk_free_count_ == 0)
            reclaim();
        if ((size == proto::datagram_budget || size == proto::max_datagram) && segmenting_ && bulk_free_count_ != 0) {
            if (segment_ != size)
                set_segment(static_cast<std::uint32_t>(size))??;
            if (segment_ == size) {
                run_ = {true, bulk_free_[--bulk_free_count_], to, segment_, 0, 0};
                append(head, body);
                return true;
            }
        }
        // An unsegmented send larger than the socket's segment size would leave as several
        // datagrams (1,224 bytes at UDP_SEND_MSG_SIZE 1,200): turn segmentation off first.
        if (segment_ != 0 && size > segment_) {
            set_segment(0)??;
            if (segment_ != 0) // the stack refused to clear it: never send a datagram it would cut
                return std::unexpected(std::make_error_code(std::errc::message_size));
        }
        if (free_count_ == 0)
            reclaim();
        if (free_count_ == 0) {
            ++stats_.send_full;
            return false;
        }
        const std::uint32_t slot = free_[--free_count_];
        const std::size_t offset = (std::size_t{rx_slots_} + slot) * stride;
        std::byte *base = static_cast<std::byte *>(memory_) + offset;
        hoshino::copy_bytes_avx512(base, head.data(), head.size());
        hoshino::copy_bytes_avx512(base + head.size(), body.data(), body.size());
        SOCKADDR_INET sa;
        (void)to_sockaddr(to, sa);
        std::memcpy(base + addr_offset, &sa, sizeof sa);
        RIO_BUF data{buffer_, static_cast<ULONG>(offset), static_cast<ULONG>(head.size() + body.size())};
        RIO_BUF remote{buffer_, static_cast<ULONG>(offset + addr_offset), sizeof(SOCKADDR_INET)};
        if (!rio_.RIOSendEx(rq_, &data, 1, nullptr, &remote, nullptr, nullptr, rio_msg_defer,
                            reinterpret_cast<PVOID>(std::uintptr_t{slot}))) {
            free_[free_count_++] = slot;
            return std::unexpected(wsa_error());
        }
        ++deferred_;
        return true;
    }
    result<void> commit() noexcept {
        if (run_.open)
            close_run()??;
        if (deferred_ != 0) {
            ++stats_.commits;
            deferred_ = 0;
            if (!rio_.RIOSend(rq_, nullptr, 0, rio_msg_commit_only, nullptr))
                return std::unexpected(wsa_error());
        }
        reclaim();
        return {};
    }

    std::span<const datagram_view> take(std::size_t max) noexcept {
        ++stats_.dequeues;
        const ULONG want = static_cast<ULONG>(max < rx_slots_ ? max : rx_slots_);
        const ULONG got = want == 0 ? 0 : rio_.RIODequeueCompletion(rx_cq_, results_.data(), want);
        if (got == rio_corrupt_cq) {
            ++stats_.receive_errors;
            return {};
        }
        std::size_t out = 0;
        for (ULONG i = 0; i < got; ++i) {
            const RIORESULT &r = results_[i];
            const auto slot = static_cast<std::uint32_t>(r.RequestContext);
            taken_[taken_count_++] = slot;
            if (r.Status != 0) {
                ++stats_.receive_errors;
                continue;
            }
            const std::byte *base = static_cast<const std::byte *>(memory_) + std::size_t{slot} * stride;
            SOCKADDR_INET sa;
            std::memcpy(&sa, base + addr_offset, sizeof sa);
            views_[out++] = datagram_view{from_sockaddr(sa), std::span<const std::byte>(base, r.BytesTransferred)};
        }
        stats_.received += out;
        return std::span<const datagram_view>(views_.data(), out);
    }
    // Reposts the slots of the last take(): all deferred but the last, which commits the batch.
    result<void> repost() noexcept {
        result<void> status{};
        std::uint32_t deferred = 0; // receives posted with rio_msg_defer, awaiting a commit
        for (std::uint32_t i = 0; i < taken_count_; ++i) {
            const std::uint32_t slot = taken_[i];
            const std::size_t offset = std::size_t{slot} * stride;
            RIO_BUF data{buffer_, static_cast<ULONG>(offset), static_cast<ULONG>(proto::path_mtu)};
            RIO_BUF remote{buffer_, static_cast<ULONG>(offset + addr_offset), sizeof(SOCKADDR_INET)};
            const DWORD flags = i + 1 < taken_count_ ? rio_msg_defer : 0;
            if (!rio_.RIOReceiveEx(rq_, &data, 1, nullptr, &remote, nullptr, nullptr, flags, reinterpret_cast<PVOID>(std::uintptr_t{slot}))) {
                ++stats_.repost_errors;
                status = std::unexpected(wsa_error());
            } else if (flags) {
                ++deferred;
            } else {
                deferred = 0; // the last post committed the batch
            }
        }
        // The committing post failed: commit the deferred ones alone, or they never receive.
        if (deferred && !rio_.RIOReceive(rq_, nullptr, 0, rio_msg_commit_only, nullptr)) {
            ++stats_.repost_errors;
            status = std::unexpected(wsa_error());
        }
        taken_count_ = 0;
        return status;
    }

private:
    struct run {
        bool open = false;
        std::uint32_t buffer = 0;
        address to{};
        std::uint32_t segment = 0, count = 0;
        std::size_t bytes = 0;
    };

    void append(std::span<const std::byte> head, std::span<const std::byte> body) noexcept {
        std::byte *at = static_cast<std::byte *>(memory_) + bulk_base_ + std::size_t{run_.buffer} * bulk_bytes + run_.bytes;
        hoshino::copy_bytes_avx512(at, head.data(), head.size());
        hoshino::copy_bytes_avx512(at + head.size(), body.data(), body.size());
        run_.bytes += head.size() + body.size();
        ++run_.count;
    }
    // Submits the run as one deferred send; the stack cuts it into run_.segment-byte datagrams.
    result<void> close_run() noexcept {
        run_.open = false;
        const std::size_t offset = bulk_base_ + std::size_t{run_.buffer} * bulk_bytes;
        SOCKADDR_INET sa;
        (void)to_sockaddr(run_.to, sa);
        std::memcpy(static_cast<std::byte *>(memory_) + offset + bulk_addr_offset, &sa, sizeof sa);
        RIO_BUF data{buffer_, static_cast<ULONG>(offset), static_cast<ULONG>(run_.bytes)};
        RIO_BUF remote{buffer_, static_cast<ULONG>(offset + bulk_addr_offset), sizeof(SOCKADDR_INET)};
        bulk_segments_[run_.buffer] = run_.count;
        if (!rio_.RIOSendEx(rq_, &data, 1, nullptr, &remote, nullptr, nullptr, rio_msg_defer,
                            reinterpret_cast<PVOID>(static_cast<std::uintptr_t>(bulk_tag | run_.buffer)))) {
            bulk_free_[bulk_free_count_++] = run_.buffer;
            return std::unexpected(wsa_error());
        }
        stats_.segmented += run_.count > 1 ? run_.count : 0;
        ++deferred_;
        return {};
    }
    // Changes the socket's segment size. Deferred sends are committed first, so none is cut at a
    // size it was not built for. If the stack refuses the option, sends stay unsegmented.
    result<void> set_segment(std::uint32_t size) noexcept {
        if (deferred_ != 0) {
            ++stats_.commits;
            deferred_ = 0;
            if (!rio_.RIOSend(rq_, nullptr, 0, rio_msg_commit_only, nullptr))
                return std::unexpected(wsa_error());
        }
        const DWORD value = size; // 0 turns segmentation off
        if (!checked::setsockopt(sock_, IPPROTO_UDP, UDP_SEND_MSG_SIZE, reinterpret_cast<const char *>(&value), sizeof value)) {
            segmenting_ = false;
            return {};
        }
        segment_ = size;
        return {};
    }
    void reclaim() noexcept {
        const ULONG got = rio_.RIODequeueCompletion(tx_cq_, results_.data(), tx_slots_ + bulk_buffers);
        if (got == rio_corrupt_cq) {
            ++stats_.send_errors;
            return;
        }
        for (ULONG i = 0; i < got; ++i) {
            const RIORESULT &r = results_[i];
            const bool bulk = (r.RequestContext & bulk_tag) != 0;
            const auto index = static_cast<std::uint32_t>(r.RequestContext);
            const std::uint64_t datagrams = bulk ? bulk_segments_[index] : 1;
            if (r.Status != 0)
                stats_.send_errors += datagrams;
            else
                stats_.sent += datagrams;
            if (bulk)
                bulk_free_[bulk_free_count_++] = index;
            else
                free_[free_count_++] = index;
        }
    }
    result<void> allocate(std::size_t bytes, bool large) noexcept {
        auto block = hoshino::memory::allocate(bytes, large);
        if (!block) return std::unexpected(std::make_error_code(std::errc::not_enough_memory));
        memory_ = block->data;
        memory_bytes_ = block->bytes;
        stats_.large_pages = block->large;
        return {};
    }
    // Closing the socket cancels outstanding requests and frees the request queue. The other
    // calls only fail for invalid handles, which are never passed.
    void close() noexcept {
        if (sock_ != INVALID_SOCKET)
            (void)::closesocket(sock_);
        if (rx_cq_ != nullptr)
            rio_.RIOCloseCompletionQueue(rx_cq_);
        if (tx_cq_ != nullptr)
            rio_.RIOCloseCompletionQueue(tx_cq_);
        if (buffer_ != rio_invalid_bufferid())
            rio_.RIODeregisterBuffer(buffer_);
        if (memory_ != nullptr)
            hoshino::memory::release(memory_);
        if (wsa_)
            (void)::WSACleanup();
    }

    bool wsa_ = false;
    SOCKET sock_ = INVALID_SOCKET;
    RIO_EXTENSION_FUNCTION_TABLE rio_{};
    void *memory_ = nullptr;
    std::size_t memory_bytes_ = 0;
    RIO_BUFFERID buffer_ = rio_invalid_bufferid();
    RIO_CQ rx_cq_ = nullptr, tx_cq_ = nullptr;
    RIO_RQ rq_ = nullptr;
    std::uint32_t rx_slots_ = 0, tx_slots_ = 0;
    detail::fixed_array<RIORESULT> results_{0};
    detail::fixed_array<datagram_view> views_{0};
    detail::fixed_array<std::uint32_t> taken_{0}, free_{0};
    std::uint32_t taken_count_ = 0, free_count_ = 0, deferred_ = 0;
    std::size_t bulk_base_ = 0;
    std::uint32_t bulk_free_[bulk_buffers]{}, bulk_segments_[bulk_buffers]{};
    std::uint32_t bulk_free_count_ = 0, segment_ = 0;
    bool segmenting_ = true;
    run run_{};
    address local_{};
    rio_stats stats_{};
};
}
