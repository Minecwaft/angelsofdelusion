export module doro:runtime;
import hoshino;
import std;
import :api;
import :wire;
import :produce;

namespace doro::detail {
// Waits for `event`, or for `ms` milliseconds on the high-resolution timer when available.
inline void wait_event(void *event, void *timer, std::uint32_t ms) noexcept {
    if (timer && hoshino::clock::arm_timer(timer, -static_cast<std::int64_t>(ms) * 10000)) {
        void *handles[]{event, timer};
        (void)hoshino::win32::wait_any(handles);
    } else
        (void)hoshino::win32::wait(event, ms);
}

inline std::byte *reserve(std::size_t bytes) noexcept {
    return hoshino::memory::reserve(bytes).value_or(nullptr);
}
inline std::byte *allocate(std::size_t bytes) noexcept {
    auto block = hoshino::memory::allocate(bytes);
    return block ? block->data : nullptr;
}
struct virtual_deleter {
    void operator()(std::byte *at) const noexcept {
        hoshino::memory::release(at);
    }
};
using virtual_block = std::unique_ptr<std::byte, virtual_deleter>;

struct elapsed_clock {
    enum class state : unsigned char { qpc_only, calibrating, verifying, tsc };
    std::int64_t origin{}, frequency{};
    hoshino::clock::clock_sample anchor{};
    hoshino::clock::tsc_calibrator calibrator;
    double us_per_tick{}, anchor_us{};
    std::uintptr_t affinity{};
    state mode = state::qpc_only;
    bool exact = false; // TSC frequency taken from KUSER_SHARED_DATA rather than measured
    std::uint64_t calibrate_at{}, next_check{};
    hoshino::win32::owned_handle verifier;
    std::atomic<unsigned char> verdict{}; // 0 while the helper runs, then 1 (agrees) or 2 (disagrees)

    elapsed_clock() = default;
    elapsed_clock(const elapsed_clock &) = delete;
    // The helper reads this object, so it must finish first.
    ~elapsed_clock() {
        if (verifier)
            hoshino::win32::join(verifier.get());
    }

    // Called by start(). Returns true when the TSC can be used immediately.
    bool open(clock_source source) noexcept;
    // Called by the writer on every pass. Returns true when it switched domains.
    bool poll() noexcept;
    double qpc_us(std::int64_t tick) const noexcept {
        return double(tick - origin) * (1e6 / frequency);
    }
    double tsc_us(std::uint64_t tick) const noexcept {
        return anchor_us + static_cast<std::int64_t>(tick - anchor.tick) * us_per_tick;
    }
    bool agrees(hoshino::clock::clock_sample point) const noexcept {
        return point.spread * us_per_tick < 5 && std::abs(tsc_us(point.tick) - qpc_us(point.qpc)) <= 5;
    }
    std::uint64_t micros(std::uint64_t raw) const noexcept {
        double us = raw & qpc_tag ? qpc_us(static_cast<std::int64_t>(raw & ~qpc_tag)) : tsc_us(raw);
        return static_cast<std::uint64_t>(std::max(0.0, us));
    }

  private:
    // Adopts a measured or exact rate: its anchor becomes the TSC origin of tsc_us().
    void adopt(const hoshino::clock::tsc_rate &rate) noexcept;
    bool every_processor_agrees() noexcept;
    static unsigned long verify(void *self) noexcept;
};

struct file_sink {
    hoshino::win32::owned_handle file;
    result write(std::span<const char> bytes) noexcept;
    result flush() noexcept;
};
// Double-buffered IoRing appends: the writer renders the next batch while the previous one is
// on its way to disk. flush() waits for every write in flight.
struct ioring_file_sink {
    static constexpr std::size_t depth = 2, buffer_bytes = 65536;
    hoshino::win32::owned_handle file;
    hoshino::win32::io_ring ring;
    hoshino::memory::fixed_array<char> buffers;
    std::array<bool, depth> busy{};
    std::size_t next{};
    std::uint64_t offset{};
    std::error_code failure;
    bool stuck{}; // waiting for completions failed
    result write(std::span<const char> bytes) noexcept;
    result flush() noexcept;
    ~ioring_file_sink() {
        drain(); // the kernel may still read the buffers
        // If waiting failed with writes still in flight, the kernel may yet read the buffers:
        // leak them rather than free memory under it.
        if (std::ranges::contains(busy, true))
            buffers.abandon();
    }

  private:
    result reap(bool wait) noexcept;
    void drain() noexcept;
};
// A real console gets UTF-16 through WriteConsoleW; a pipe or file gets the UTF-8 bytes.
struct console_sink {
    hoshino::win32::handle out{};
    bool console{};
    hoshino::memory::fixed_array<wchar_t> wide;
    result write(std::span<const char> bytes) noexcept;
    result flush() noexcept;
};
std::expected<file_sink, std::error_code> open_file_sink(const std::filesystem::path &) noexcept;
std::expected<std::unique_ptr<ioring_file_sink>, std::error_code> open_ioring_sink(const std::filesystem::path &) noexcept;
std::expected<console_sink, std::error_code> open_console_sink() noexcept;

struct alignas(64) ring {
    [[=std::meta::effects::region{^^lease_storage}]] lease *control{};
    [[=std::meta::effects::region{^^ring_bytes}]] std::byte *bytes{};
    std::size_t mask{};
    std::uint64_t rendered{}, last_us{};
    std::uint32_t thread_id{};
    char thread_text[16]{};
    std::uint8_t thread_length{};
    hoshino::win32::mapped_view<std::byte> first_view, second_view;
};
// Maps every ring as a mirrored pair. Returns false when the mirror is unavailable.
bool map_rings(std::span<ring> rings, std::size_t capacity) noexcept;
// Allocates the producers' TEB TLS slot (ticket_slot) once per process. False when no inline
// TLS slot is free.
bool reserve_ticket_slot() noexcept;
// Whether every call-site descriptor lies within 2^23 bytes of the .doro$a marker, as the
// 8-byte header requires (writer.cpp).
bool sites_addressable() noexcept;

struct session;
struct batch_emitter {
    session *owner;
    void operator()(output &) const noexcept;
};
struct sink_slot {
    sink_ref ref;
    bool failed = false;
};
struct session {
    enum class control : unsigned char { flush, stop, sample };
    const std::size_t count, capacity, drain_quota;
    const std::uint32_t idle_ms;
    const std::uint64_t epoch;
    bool mirrored{};
    hoshino::memory::fixed_array<ring> rings;
    doro::detail::virtual_block arena; // fallback storage when the mirror is unavailable
    hoshino::memory::fixed_array<std::byte> scratch;
    hoshino::memory::fixed_array<std::uint64_t> targets;
    hoshino::memory::fixed_array<std::atomic<std::uint64_t>> occupied;
    const std::size_t words;
    std::size_t rotation{};
    elapsed_clock clock;
    // Sink storage lives with the session; sink_ref only borrows it.
    std::optional<file_sink> file;
    std::unique_ptr<ioring_file_sink> ioring;
    std::optional<console_sink> console;
    std::inplace_vector<sink_slot, 3> sinks;
    std::atomic<std::uint64_t> no_slot{}, written{}, errors{};
    std::error_code first_error; // writer-owned; read by control threads after an ack
    std::atomic<std::uint32_t> request{}, ack{};
    hoshino::win32::owned_handle wake, timer, worker;
    std::atomic<bool> parked{};
    control requested{}; // Transferred to the worker by the request/ack handshake.
    statistics measured{};
    std::uint64_t processed{};
    alignas(64) std::array<char, 65536> buffer;
    batch_emitter emitter{this};
    output out{buffer.data(), buffer.size(), 0, emitter};
    std::uint64_t pending_lines{}, reported_full{}, reported_large{}, reported_slots{};
    std::uint64_t now_tsc{}, now_qpc{}; // drain()'s clock readings; now_qpc is read on demand

    session(const options &o, std::uint64_t generation) noexcept;
    bool allocated() const noexcept {
        return rings && scratch && targets && occupied && (mirrored || arena);
    }
    [[=std::meta::effects::trusted, =std::meta::effects::modifies_object]]
    void failed(std::error_code code) noexcept;
    void emit() noexcept;
    void flush_sinks() noexcept;
    statistics snapshot() const noexcept;
    void report_losses() noexcept;
    void line(header h, const site &where, ring &q, reader &in) noexcept;
    bool drain(ring &q) noexcept;
    void recycle(std::uint64_t &seen, bool &pending) noexcept;
    void idle_wait(std::uint32_t seq) noexcept;
    void run() noexcept;
    result barrier(control what) noexcept;
    // The barrier handshake. A control thread posts a request with its drain targets; the
    // worker answers once every ring reached its target.
    std::uint32_t post(control what) noexcept;
    bool due() const noexcept;
    void acknowledge(std::uint32_t seq) noexcept;
};

// Leases live in a reserved address range that is committed on demand and never released,
// so a thread-local ticket may keep pointing at its lease across sessions and process exit.
class lease_directory {
    std::byte *base = nullptr;
    std::size_t committed = 0;

  public:
    static constexpr std::size_t limit = 4096; // the producer_slots bound in options
    lease &operator[](std::size_t i) noexcept {
        return reinterpret_cast<lease *>(base)[i];
    }
    bool reserve(std::size_t n) noexcept;
};
struct runtime {
    hoshino::win32::srw_lock controls;
    std::unique_ptr<session> running;
    lease_directory leases;
    std::uint64_t generation{};
    statistics last{};
};
// Never destroyed: TLS callbacks may run during process teardown.
template <class T> union immortal {
    T value;
    constexpr immortal() : value() {}
    ~immortal() {}
};
constinit immortal<runtime> process{};
extern session *current; // Registration gate protects first-use access against shutdown.
inline constexpr std::uint64_t shutting = std::uint64_t{1} << 63;
extern constinit std::atomic<std::uint64_t> registration, retirements;
// Serializes the lifetime of native TLS addresses between the PE detach callback and stop().
extern constinit std::atomic<bool> detaching;
struct detach_lock {
    detach_lock() noexcept;
    ~detach_lock();
};
}
