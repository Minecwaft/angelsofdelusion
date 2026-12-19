module doro;
import std;
import hoshino;
import :runtime;

namespace doro::detail {
constinit ticket tickets[ticket_limit + 1]{};
constinit std::uint32_t ticket_slot{};
constinit configuration config{};
session *current{};
constinit std::atomic<std::uint64_t> registration{shutting}, retirements{};

// fast_epoch doubles as the lease state of an idle slot in the ticket's generation.
static_assert(std::to_underlying(slot_mode::idle) == 1);

bool lease_directory::reserve(std::size_t n) noexcept {
    constexpr auto page = std::size_t{65536};
    if (n > limit)
        return false;
    if (!base && !(base = doro::detail::reserve(limit * sizeof(lease))))
        return false;
    auto needed = (n * sizeof(lease) + page - 1) / page * page;
    if (needed <= committed)
        return true;
    if (!hoshino::memory::commit(base + committed, needed - committed))
        return false;
    for (auto i = committed / sizeof(lease); i < needed / sizeof(lease); ++i)
        std::construct_at(&(*this)[i]);
    committed = needed;
    return true;
}

bool map_rings(std::span<ring> rings, std::size_t capacity) noexcept {
    hoshino::win32::mirror_mapper mapper;
    if (!mapper.open(capacity, rings.size()))
        return false;
    for (std::size_t i = 0; i < rings.size(); ++i) {
        auto m = mapper.map(i);
        if (!m)
            return false;
        auto &q = rings[i];
        q.bytes = m->base;
        q.first_view = std::move(m->first);
        q.second_view = std::move(m->second);
    }
    for (auto &q : rings)
        hoshino::win32::prefault(q.bytes, 2 * capacity);
    return true;
}

constinit std::atomic<bool> detaching{};
// Threads predating startup attach on first use. Clear lease ownership before recycling a ticket.
namespace {
// Fresh tickets come from a lock-free bump counter; only reuse takes the lock.
constinit std::atomic<std::uint32_t> next_ticket{1}, free_count{};
constinit std::uint32_t free_tickets[ticket_limit];
constinit std::atomic<bool> slot_ready{};
std::uint32_t attach_ticket() noexcept {
    std::uint32_t index = 0;
    if (free_count.load(relaxed)) {
        detach_lock guard;
        if (auto n = free_count.load(relaxed)) {
            index = free_tickets[n - 1];
            free_count.store(n - 1, relaxed);
        }
    }
    if (!index && next_ticket.load(relaxed) <= ticket_limit) {
        index = next_ticket.fetch_add(1, relaxed);
        if (index > ticket_limit)
            index = 0; // lost a race for the last ticket; the counter stays past the limit
    }
    if (index) {
        std::construct_at(&tickets[index]); // a fresh ticket; nothing else holds this index yet
        hoshino::win32::set_tls_value(ticket_slot, index);
    }
    return index;
}
}
// The calling thread's ticket, or nullptr before the slot exists or the thread attaches.
ticket *calling_ticket() noexcept {
    if (!slot_ready.load(acquire))
        return nullptr;
    const auto index = hoshino::win32::tls_value(ticket_slot);
    return index ? &tickets[index] : nullptr;
}
bool reserve_ticket_slot() noexcept {
    if (slot_ready.load(acquire))
        return true;
    auto index = hoshino::win32::inline_tls_index();
    if (!index)
        return false;
    ticket_slot = *index;
    slot_ready.store(true, release);
    return true;
}
detach_lock::detach_lock() noexcept {
    while (detaching.exchange(true, acquire))
        hoshino::win32::pause();
}
detach_lock::~detach_lock() {
    detaching.store(false, release);
}
namespace {
void thread_event(void *, unsigned long reason, void *) noexcept {
    if (reason == hoshino::win32::thread_attach) {
        // Runs under the loader lock: attach_ticket only bumps a counter and sets the TLS slot.
        if (slot_ready.load(acquire))
            (void)attach_ticket();
        return;
    }
    auto *ticket = reason == hoshino::win32::thread_detach ? calling_ticket() : nullptr;
    if (!ticket)
        return;
    detach_lock guard;
    auto &local = *ticket;
    if (auto *lane = local.control; lane && lane->owner.load(acquire) == &local) {
        lane->owner.store(nullptr, release);
        // Retire the slot only if it is still idle in the generation this thread joined.
        auto expected = local.fast_epoch;
        if (lane->state.compare_exchange_strong(expected,
                                                  slot_state::make(local.fast_epoch, on_retire<slot_mode::idle>()), release))
            retirements.fetch_add(1, release);
    }
    local.control = nullptr;
    // Late TLS callbacks must never see a ticket already recycled to another thread.
    local.fast_epoch = 1;
    hoshino::win32::set_tls_value(ticket_slot, 0);
    const auto n = free_count.load(relaxed);
    free_tickets[n] = static_cast<std::uint32_t>(ticket - tickets);
    free_count.store(n + 1, relaxed);
}
}
// Keep the TLS callback with register_producer so static linking retains it.
[[gnu::section(".CRT$XLY"), gnu::used]] constinit const hoshino::win32::tls_callback tls_callback = thread_event;

void notify_backlog() noexcept {
    // A lease keeps current alive until commit returns.
    session *s = current;
    if (s == nullptr)
        return;
    if (s->parked.load(relaxed) && s->parked.exchange(false, relaxed))
        hoshino::win32::signal(s->wake.get());
}

std::uint32_t register_producer() noexcept {
    auto previous = registration.fetch_add(1, acquire);
    if (previous & shutting) {
        registration.fetch_sub(1, release);
        return 0;
    }
    auto &s = *current;
    auto ticket = static_cast<std::uint32_t>(ticket_index());
    if (!ticket && !(ticket = attach_ticket())) {
        s.no_slot.fetch_add(1, relaxed);
        registration.fetch_sub(1, release);
        return 0;
    }
    auto &local = tickets[ticket];
    // Already registered in this session: a caller that read a stale index (sentinel) must not
    // claim a second ring slot for the same ticket.
    if (local.control && local.fast_epoch == slot_state::make(s.epoch, slot_mode::idle)) {
        registration.fetch_sub(1, release);
        return ticket;
    }
    const auto tid = hoshino::win32::thread_id();
    std::size_t index = (static_cast<std::uint64_t>(tid) * 2654435761u >> 8) % s.count;
    bool found = false;
    for (std::size_t i = 0; i < s.count && !found; ++i) {
        auto &q = s.rings[index];
        auto expected = slot_state::make(s.epoch, slot_mode::free_slot);
        if (q.control->state.compare_exchange_strong(
                expected, slot_state::make(s.epoch, on_claim<slot_mode::free_slot>()), acquire)) {
            q.thread_id = tid;
            q.thread_length =
                static_cast<std::uint8_t>(std::to_chars(q.thread_text, q.thread_text + sizeof(q.thread_text), tid).ptr -
                                          q.thread_text);
            s.occupied[index / 64].fetch_or(std::uint64_t{1} << (index % 64), release);
            local.control = q.control;
            local.fast_epoch = slot_state::make(s.epoch, slot_mode::idle);
            local.bytes = q.bytes;
            local.mask = q.mask;
            auto pos = q.control->published.load(relaxed);
            local.position.store(pos | 1, relaxed);
            local.limit = pos + s.capacity;
            q.control->owner.store(&local, release);
            found = true;
        } else if (++index == s.count)
            index = 0;
    }
    if (!found)
        s.no_slot.fetch_add(1, relaxed);
    registration.fetch_sub(1, release);
    return found ? ticket : 0;
}
}
