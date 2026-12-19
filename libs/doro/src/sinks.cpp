module doro;
import hoshino;
import std;
import :runtime;

namespace doro::detail {
result file_sink::write(std::span<const char> bytes) noexcept {
    return hoshino::win32::write_all(file.get(), bytes);
}
result file_sink::flush() noexcept {
    // WriteFile has no user-mode buffer. Like the old fflush, this does not force the disk cache.
    return {};
}
std::expected<file_sink, std::error_code> open_file_sink(const std::filesystem::path &path) noexcept {
    return hoshino::win32::open_append(path.c_str()).transform([](hoshino::win32::owned_handle h) { return file_sink{std::move(h)}; });
}

result ioring_file_sink::reap(bool wait) noexcept {
    auto r = ring.reap(wait, [&](std::uintptr_t tag, std::error_code code) {
        busy[tag] = false;
        if (code && !failure)
            failure = code;
    });
    if (!r) {
        stuck = true; // the wait failed: in-flight buffers can no longer be tracked
        if (!failure)
            failure = r.error();
    }
    if (failure)
        return std::unexpected(failure);
    return {};
}
// Waits until the kernel holds no buffer, even after a write failed: the buffers and the file
// must outlive every write in flight. Gives up only when waiting itself fails.
void ioring_file_sink::drain() noexcept {
    while (!stuck && std::ranges::contains(busy, true))
        (void)reap(true);
}
result ioring_file_sink::write(std::span<const char> bytes) noexcept {
    while (!bytes.empty()) {
        while (busy[next])
            if (auto r = reap(true); !r) {
                drain();
                return r;
            }
        auto n = std::min(bytes.size(), buffer_bytes);
        auto *slot = buffers.get() + next * buffer_bytes;
        std::memcpy(slot, bytes.data(), n);
        if (auto r = ring.write(file.get(), {slot, n}, offset, next); !r) {
            drain();
            return std::unexpected(failure = r.error());
        }
        busy[next] = true;
        offset += n;
        next = (next + 1) % depth;
        bytes = bytes.subspan(n);
    }
    return reap(false);
}
result ioring_file_sink::flush() noexcept {
    drain();
    return failure ? result{std::unexpected(failure)} : result{};
}
std::expected<std::unique_ptr<ioring_file_sink>, std::error_code>
open_ioring_sink(const std::filesystem::path &path) noexcept {
    auto file = hoshino::win32::open_overlapped(path.c_str())??;
    auto size = hoshino::win32::file_size(file.get())??;
    std::unique_ptr<ioring_file_sink> sink{new (std::nothrow) ioring_file_sink};
    if (!sink) return std::unexpected(std::make_error_code(std::errc::not_enough_memory));
    sink->buffers = hoshino::memory::fixed_array<char>::open(ioring_file_sink::depth * ioring_file_sink::buffer_bytes)??;
    sink->ring.open(ioring_file_sink::depth)??;
    sink->file = std::move(file);
    sink->offset = size;
    return sink;
}

result console_sink::write(std::span<const char> bytes) noexcept {
    if (!console)
        return hoshino::win32::write_all(out, bytes);
    // Every UTF-8 code unit yields at most one UTF-16 unit, so one batch always fits.
    auto n = hoshino::win32::widen_utf8({bytes.data(), bytes.size()}, {wide.get(), 65536})??;
    return hoshino::win32::write_console(out, {wide.get(), n});
}
result console_sink::flush() noexcept {
    return {};
}
std::expected<console_sink, std::error_code> open_console_sink() noexcept {
    console_sink sink{hoshino::win32::standard_error()};
    if (!sink.out)
        return std::unexpected(std::make_error_code(std::errc::bad_file_descriptor));
    sink.console = hoshino::win32::is_console(sink.out);
    if (sink.console)
        sink.wide = hoshino::memory::fixed_array<wchar_t>::open(65536)??;
    return sink;
}
}
