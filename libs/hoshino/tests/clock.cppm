export module hoshino_tests.clock;
import std;
import hoshino;
import madi;

export namespace hoshino_tests::clock {
[[=madi::Suite{"clock", "samples are ordered and narrow"}]] void samples() {
    const auto a = hoshino::clock::sample_clock();
    const auto b = hoshino::clock::sample_clock();
    madi::EXPECT!(hoshino::clock::qpc_frequency() > 0);
    madi::EXPECT!(b.qpc >= a.qpc && b.tick > a.tick);
    madi::EXPECT!(a.spread < 1'000'000); // the narrowest of 12 pairs is far below a millisecond
}

[[=madi::Suite{"clock", "the process origin is fixed and times count up from it"}]] void origin() {
    const auto o = hoshino::clock::origin();
    madi::EXPECT!(hoshino::clock::origin() == o && o <= hoshino::clock::qpc());
    madi::EXPECT!(hoshino::clock::to_origin_us(o) == 0u && hoshino::clock::to_origin_us(o - 1) == 0u);
    const auto f = hoshino::clock::qpc_frequency();
    madi::EXPECT!(hoshino::clock::to_origin_us(o + f) == 1'000'000u);         // one second of counts
    madi::EXPECT!(hoshino::clock::to_origin_us(o + f * 86'400 * 400) == 86'400ull * 400 * 1'000'000); // no overflow
    const auto a = hoshino::clock::since_origin_us(), b = hoshino::clock::since_origin_us();
    madi::EXPECT!(b >= a);
}

[[=madi::Suite{"clock", "calibrated_tsc_hz snaps to a nearby whole MHz only inside the uncertainty"}]]
void calibration_math() {
    const hoshino::clock::clock_sample first{1000, 0, 40}, close{400'001'040, 1'000'000, 40};
    madi::EXPECT!(hoshino::clock::calibrated_tsc_hz(first, close, 10'000'000) == 4e9);
    const hoshino::clock::clock_sample far{400'401'000, 1'000'000, 40};
    madi::EXPECT!(hoshino::clock::calibrated_tsc_hz(first, far, 10'000'000) == 4.004e9);
}

[[=madi::Suite{"clock", "exact_tsc, when present, agrees with the samples"}]] void exact() {
    const auto m = hoshino::clock::exact_tsc();
    if (!m)
        return; // QPC goes through the hypervisor page on this machine; nothing to check
    madi::EXPECT!(m->shift >= 0 && m->shift <= 31);
    const auto s = hoshino::clock::sample_clock();
    const auto predicted = static_cast<std::int64_t>((s.tick + m->bias) >> m->shift);
    madi::EXPECT!(std::abs(predicted - s.qpc) <= static_cast<std::int64_t>((s.spread >> m->shift) + 1));
}
}
