export module hoshino:win32;
import std;
import :result;

export namespace hoshino::win32 {
enum class fails : unsigned char {
    deduce,         // from the return type (see above); rejected when the type does not decide it
    zero,           // a BOOL (or count, or handle) that is zero on failure; the error is GetLastError
    null,           // a pointer or handle that is null on failure; the error is GetLastError
    invalid_handle, // INVALID_HANDLE_VALUE on failure; the error is GetLastError
    hresult,        // a negative HRESULT; a FACILITY_WIN32 code is reported as its Win32 error
    ntstatus,       // a negative NTSTATUS, reported as its raw value
    invalid_count,  // UINT(-1) on failure. Zero is a successful empty read.
    socket_error,   // SOCKET_ERROR (-1) on failure; the error comes from `error` (WSAGetLastError)
    status,         // the return value is itself the error code, zero on success (WSAStartup)
    negative,       // a negative status is the error (VkResult); a non-negative status is returned
};

// The category of fails::negative codes: the API's own status value, unchanged.
inline const std::error_category &status_category() noexcept {
    struct category final : std::error_category {
        const char *name() const noexcept override { return "status"; }
        std::string message(int value) const override { return "status " + std::to_string(value); }
    };
    static const category instance;
    return instance;
}

struct adapter {
    std::meta::info function;
    fails how = fails::deduce;
    // The call that reports the error code for zero, null, invalid_handle and socket_error. Null
    // selects ::GetLastError.
    std::meta::info error{};
};

// The convention a return type implies. Reflection keeps the SDK's alias names, so HRESULT and
// NTSTATUS (both long) and BOOL (int) are told apart by spelling.
consteval fails deduced_failure(std::meta::info fn, std::meta::info ret) {
    using namespace std::meta;
    if (is_type_alias(ret)) {
        const auto alias = identifier_of(ret);
        if (alias == "HRESULT") return fails::hresult;
        if (alias == "NTSTATUS") return fails::ntstatus;
        if (alias == "BOOL" || alias == "WINBOOL") return fails::zero;
    }
    const auto type = dealias(ret);
    if (is_enum_type(type) && has_identifier(type) && identifier_of(type) == "VkResult") return fails::negative;
    if (is_pointer_type(type)) return fails::null;
    throw exception(u8"hoshino::win32: the return type does not imply a failure convention; name one", fn);
}

// Queues one wrapper per adapter into the namespace `into`.
consteval void inject_checked(std::meta::info into, std::span<const adapter> adapters) {
    using namespace std::meta;
    for (const auto &[fn, declared, error] : adapters) {
        const auto name = id(identifier_of(fn));
        // A function-pointer variable contributes its pointee's signature, whose parameters are types.
        const auto signature = is_variable(fn) ? remove_pointer(type_of(fn)) : fn;
        const auto ret = return_type_of(signature);
        const auto how = declared == fails::deduce ? deduced_failure(fn, ret) : declared;
        std::vector<token_sequence> params, args;
        unsigned index = 0;
        for (auto p : parameters_of(signature)) {
            const auto type = is_type(p) ? p : type_of(p);
            const auto arg = id("p", std::to_string(index++));
            params.push_back(^^{ $type $arg });
            if (is_variable(fn)) args.push_back(^^{ $arg });
        }
        const token_sequence ps = ^^{ ${params...} };
        const auto as = is_variable(fn) ? ^^{ ${args...} } : parameter_list(fn);
        // A failing call that left no error code still reports one (ERROR_GEN_FAILURE).
        const token_sequence last = error == info{} ? ^^{ ::GetLastError() } : ^^{ $error() };
        const token_sequence code = ^^{
            std::error_code(static_cast<int>(hoshino_error ? hoshino_error : 31u), std::system_category())
        };
        const auto wrapper = match (how) -> token_sequence {
            case fails::deduce => throw "unreachable: the convention was deduced above";
            case fails::zero => ^^{
                inline hoshino::result<void> $name($ps) noexcept {
                    if (!$fn($as)) {
                        const auto hoshino_error = static_cast<unsigned>($last);
                        return std::unexpected($code);
                    }
                    return {};
                }
            };
            case fails::null => ^^{
                inline hoshino::result<$ret> $name($ps) noexcept {
                    if (auto r = $fn($as); r)
                        return r;
                    const auto hoshino_error = static_cast<unsigned>($last);
                    return std::unexpected($code);
                }
            };
            case fails::invalid_handle => ^^{
                inline hoshino::result<$ret> $name($ps) noexcept {
                    auto r = $fn($as);
                    if (r != reinterpret_cast<$ret>(static_cast<std::intptr_t>(-1)))
                        return r;
                    const auto hoshino_error = static_cast<unsigned>($last);
                    return std::unexpected($code);
                }
            };
            case fails::invalid_count => ^^{
                inline hoshino::result<$ret> $name($ps) noexcept {
                    const auto count = $fn($as);
                    if (count != static_cast<$ret>(-1))
                        return count;
                    const auto hoshino_error = static_cast<unsigned>($last);
                    return std::unexpected($code);
                }
            };
            case fails::socket_error => ^^{
                inline hoshino::result<void> $name($ps) noexcept {
                    if ($fn($as) != -1)
                        return {};
                    const auto hoshino_error = static_cast<unsigned>($last);
                    return std::unexpected($code);
                }
            };
            case fails::hresult => ^^{
                inline hoshino::result<void> $name($ps) noexcept {
                    const auto hr = static_cast<std::int32_t>($fn($as));
                    if (hr >= 0)
                        return {};
                    // HRESULT_FROM_WIN32 keeps the Win32 code in the low word.
                    const auto value = (hr & 0x1FFF0000) == 0x00070000 ? hr & 0xFFFF : hr;
                    return std::unexpected(std::error_code(value, std::system_category()));
                }
            };
            case fails::ntstatus => ^^{
                inline hoshino::result<void> $name($ps) noexcept {
                    if (const auto status = static_cast<std::int32_t>($fn($as)); status < 0)
                        return std::unexpected(std::error_code(status, std::system_category()));
                    return {};
                }
            };
            case fails::negative => ^^{
                inline hoshino::result<$ret> $name($ps) noexcept {
                    const auto value = $fn($as);
                    if (static_cast<std::int64_t>(value) >= 0)
                        return value;
                    return std::unexpected(std::error_code(static_cast<int>(value), hoshino::win32::status_category()));
                }
            };
            case fails::status => ^^{
                inline hoshino::result<void> $name($ps) noexcept {
                    if (const auto value = $fn($as); value != 0)
                        return std::unexpected(std::error_code(static_cast<int>(value), std::system_category()));
                    return {};
                }
            };
        };
        queue_injection(into, wrapper);
    }
}
}
