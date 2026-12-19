module doro;
import std;
import hoshino;
import :runtime;

namespace doro::detail {
std::uint64_t qpc_stamp() noexcept {
    return static_cast<std::uint64_t>(hoshino::clock::qpc()) << stamp_shift | qpc_flag;
}

bool elapsed_clock::open(clock_source source) noexcept {
    origin = hoshino::clock::origin(); // the process timeline every library shares
    frequency = hoshino::clock::qpc_frequency();
    mode = state::qpc_only;
    if (source != clock_source::automatic || !hoshino::clock::invariant_tsc() || !hoshino::win32::single_processor_group())
        return false;
    affinity = hoshino::win32::process_affinity();
    if (!affinity)
        return false;
    if (auto rate = calibrator.start()) {
        adopt(*rate);
        mode = state::tsc;
        next_check = hoshino::win32::tick_count() + 250;
        return true;
    }
    // Measure in the background: the writer finishes the calibration 12 ms from now.
    calibrate_at = hoshino::win32::tick_count() + 12;
    mode = state::calibrating;
    return false;
}

// An exact rate comes from Windows' own QPC = (TSC + bias) >> shift mapping, so no calibration
// interval is needed; hoshino::clock::tsc_calibrator decides which kind this is.
void elapsed_clock::adopt(const hoshino::clock::tsc_rate &rate) noexcept {
    us_per_tick = 1e6 / rate.hz;
    anchor = rate.anchor;
    anchor_us = (rate.anchor_qpc - double(origin)) * (1e6 / frequency);
    exact = rate.exact;
}
unsigned long elapsed_clock::verify(void *self) noexcept {
    auto &clock = *static_cast<elapsed_clock *>(self);
    clock.verdict.store(clock.every_processor_agrees() ? 1 : 2, release);
    return 0;
}

// Runs on the helper thread started by poll(), which briefly visits each allowed processor.
bool elapsed_clock::every_processor_agrees() noexcept {
    auto bits = affinity;
    auto old = hoshino::win32::set_thread_affinity(bits & -bits);
    if (!old)
        return false;
    bool valid = true;
    while (bits && valid) {
        auto bit = bits & -bits;
        valid = hoshino::win32::set_thread_affinity(bit) && agrees(hoshino::clock::sample_clock());
        bits ^= bit;
    }
    hoshino::win32::set_thread_affinity(old);
    return valid;
}

bool elapsed_clock::poll() noexcept {
    const auto now = hoshino::win32::tick_count();
    return match (mode) -> bool {
        case state::qpc_only => false;
        case state::calibrating => do {
            if (now < calibrate_at)
                do_return false;
            mode = state::qpc_only;
            const auto rate = calibrator.finish();
            if (!rate)
                do_return false;
            adopt(*rate);
            verdict.store(0, relaxed);
            if (auto helper = hoshino::win32::start_thread(&verify, this, L"doro clock check")) {
                verifier = *std::move(helper);
                mode = state::verifying;
            }
            do_return false;
        };
        case state::verifying => do {
            const auto v = verdict.load(acquire);
            if (!v)
                do_return false;
            hoshino::win32::join(verifier.get());
            verifier = {};
            mode = v == 1 ? state::tsc : state::qpc_only;
            next_check = now + 250;
            do_return mode == state::tsc;
        };
        case state::tsc => do {
            if (now < next_check)
                do_return false;
            next_check = now + 250;
            // An exact mapping is how Windows itself derives QPC, so only an affinity change can
            // invalidate it; sampling would only turn a scheduling hiccup into a false downgrade.
            if (hoshino::win32::process_affinity() == affinity && (exact || agrees(hoshino::clock::sample_clock())))
                do_return false;
            mode = state::qpc_only;
            do_return true;
        };
    };
}
}
