module;
#include <immintrin.h>
export module rio:types;
import std;
import hoshino;

export namespace rio {
using u64 = std::uint64_t;
inline constexpr unsigned rate = 48000, quantum = 512, voice_count = 64, unity = 65536;
enum class error {
    argument,
    full,
    stale,
    order,
    unsupported,
    busy,
    missing,
    format,
    period,
    device,
    buffer,
    reset,
    timeout
};
using failure = hoshino::failure<error, long>;
template <class T> using result = hoshino::result<T, failure>;
inline auto fail(error e, long native = 0, std::string_view where = {}) noexcept {
    return std::unexpected(failure{e, native, where});
}
struct bank_handle {
    unsigned generation{};
};
using clip_handle = hoshino::handle<struct clip_tag>;
using voice_handle = hoshino::handle<struct voice_tag>;
enum class bus : unsigned char { effects, music };
struct stereo {
    float l{}, r{};
};
struct pcm16 {
    std::int16_t l, r;
};
struct mixer_config {
    float master = 1, ceiling = 1;
};
struct statistics {
    u64 frames{}, steals{}, rejected{}, stale{}, starved{}, late{}, lost_replies{}, peak{}, queue_peak{},
        tail_overflows{};
};
enum class backend { wasapi_shared, wasapi_exclusive };
enum class format { f32, s16, s24, s24_in_32, s32 };
// Device-thread events for hoshino::trace_ref sinks (doro::trace<rio::trace_event>()). `value` by
// kind is noted after each description. The sink runs on the audio thread: keep it non-blocking.
enum class trace_kind : std::uint8_t {
    deadline_missed [[=hoshino::trace_info{hoshino::trace_level::warning,
                                          "an audio callback took longer than its period"}]], // ns spent
    starved [[=hoshino::trace_info{hoshino::trace_level::warning,
                                  "a stream ran out of decoded samples"}]], // starved samples in the callback
    unprioritized [[=hoshino::trace_info{hoshino::trace_level::warning,
                                        "the audio thread runs without MMCSS Pro Audio scheduling"}]], // Win32 error
};
struct trace_event {
    trace_kind kind;
    u64 value;
};
using trace_ref = hoshino::trace_ref<trace_event>;
struct device_config {
    backend selected = backend::wasapi_shared;
    std::wstring device{};
    unsigned buffer_frames{};
    trace_ref trace{};
};
struct device_info {
    std::wstring id, name;
    format encoding{};
    unsigned period{}, capacity{}, latency_frames{};
    bool conversion{};
    bool prioritized{}; // the audio thread joined MMCSS "Pro Audio" (false: normal priority)
};
constexpr unsigned width(format f) noexcept {
    return match (f) -> unsigned {
        case format::s16 => 2u;
        case format::s24 => 3u;
        case format::s24_in_32 => 4u;
        case format::s32 => 4u;
        case format::f32 => 4u;
    };
}
// Non-finite samples become silence; finite ones clamp to [-c, c].
inline float limit(float x, float c) noexcept { return std::isfinite(x) ? std::clamp(x, -c, c) : 0.f; }
inline float saturate(float x) noexcept { return limit(x, 1.f); }
inline void store(std::byte *p, format f, float x) noexcept {
    x = saturate(x);
    if (f == format::f32) {
        std::memcpy(p, &x, 4);
        return;
    }
    const unsigned bits = match (f) -> unsigned {
        case format::s16 => 16u;
        case format::s32 => 32u;
        case _ => 24u;
    };
    double scale = double(1ull << (bits - 1));
    auto value = static_cast<std::int32_t>(std::min(scale - 1, std::nearbyint(double(x) * scale)));
    unsigned raw = unsigned(value) << (f == format::s24_in_32 ? 8 : 0);
    std::memcpy(p, &raw, width(f));
}
struct planar {
    alignas(64) float left[quantum], right[quantum];
};
namespace detail {
// store() for 16 samples: silence for non-finite values, clamp to [-1, 1], then round to
// nearest even at the format's scale with the positive full scale pulled down by one code.
inline __m512i to_pcm(__m512 x, float scale) noexcept {
    x = _mm512_maskz_mov_ps(~_mm512_fpclass_ps_mask(x, 0x99), x); // QNaN, +-Inf, SNaN -> 0
    x = _mm512_min_ps(_mm512_max_ps(x, _mm512_set1_ps(-1.f)), _mm512_set1_ps(1.f));
    const __m512 scaled = _mm512_mul_ps(x, _mm512_set1_ps(scale));
    const __m512i v = _mm512_cvt_roundps_epi32(scaled, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
    // Full scale itself does not fit s32 (the conversion would return INT_MIN), and rounding can
    // reach it from below in the narrower formats.
    if (scale == 2147483648.f) {
        const __mmask16 top = _mm512_cmp_ps_mask(x, _mm512_set1_ps(1.f), _CMP_EQ_OQ);
        return _mm512_mask_mov_epi32(v, top, _mm512_set1_epi32(2147483647));
    }
    return _mm512_min_epi32(v, _mm512_set1_epi32(int(scale) - 1));
}
}
// Interleaves stereo frames: left then right, width(f) bytes each. AVX-512 handles 16 frames at
// a time with the same results as store().
[[=hoshino::hot]] inline void convert(const planar &src, unsigned count, format f, std::byte *out) noexcept {
    const unsigned stride = width(f);
    const __m512i lo = _mm512_setr_epi32(0, 16, 1, 17, 2, 18, 3, 19, 4, 20, 5, 21, 6, 22, 7, 23);
    const __m512i hi = _mm512_setr_epi32(8, 24, 9, 25, 10, 26, 11, 27, 12, 28, 13, 29, 14, 30, 15, 31);
    // Keeps the low three bytes of each 32-bit lane: 16 samples become 48 bytes.
    const __m512i pack24 = _mm512_setr_epi32(0x04020100, 0x09080605, 0x0e0d0c0a, 0x14121110, 0x19181615,
                                             0x1e1d1c1a, 0x24222120, 0x29282625, 0x2e2d2c2a, 0x34323130,
                                             0x39383635, 0x3e3d3c3a, 0, 0, 0, 0);
    const float scale = match (f) -> float {
        case format::s16 => 32768.f;
        case format::s32 => 2147483648.f;
        case _ => 8388608.f;
    };
    unsigned i = 0;
    for (; i + 16 <= count; i += 16) {
        auto *p = out + i * 2 * stride;
        const __m512 l = _mm512_load_ps(src.left + i), r = _mm512_load_ps(src.right + i);
        if (f == format::f32) {
            const __m512 zero = _mm512_setzero_ps(), one = _mm512_set1_ps(1.f), neg = _mm512_set1_ps(-1.f);
            auto clean = [&](__m512 x) {
                x = _mm512_mask_mov_ps(x, _mm512_fpclass_ps_mask(x, 0x99), zero);
                return _mm512_min_ps(_mm512_max_ps(x, neg), one);
            };
            const __m512 a = clean(l), b = clean(r);
            _mm512_storeu_ps(p, _mm512_permutex2var_ps(a, lo, b));
            _mm512_storeu_ps(p + 64, _mm512_permutex2var_ps(a, hi, b));
            continue;
        }
        const __m512i a = detail::to_pcm(l, scale), b = detail::to_pcm(r, scale);
        __m512i first = _mm512_permutex2var_epi32(a, lo, b), second = _mm512_permutex2var_epi32(a, hi, b);
        match (f) {
            case format::s16 => {
                _mm256_storeu_si256(reinterpret_cast<__m256i *>(p), _mm512_cvtepi32_epi16(first));
                _mm256_storeu_si256(reinterpret_cast<__m256i *>(p + 32), _mm512_cvtepi32_epi16(second));
            }
            case format::s24 => {
                constexpr __mmask64 bytes48 = (__mmask64(1) << 48) - 1;
                _mm512_mask_storeu_epi8(p, bytes48, _mm512_permutexvar_epi8(pack24, first));
                _mm512_mask_storeu_epi8(p + 48, bytes48, _mm512_permutexvar_epi8(pack24, second));
            }
            case format::s24_in_32 or format::s32 => {
                if (f == format::s24_in_32) {
                    first = _mm512_slli_epi32(first, 8);
                    second = _mm512_slli_epi32(second, 8);
                }
                _mm512_storeu_si512(p, first);
                _mm512_storeu_si512(p + 64, second);
            }
            case format::f32 => {}
        };
    }
    for (; i < count; ++i) {
        store(out + i * 2 * stride, f, src.left[i]);
        store(out + (i * 2 + 1) * stride, f, src.right[i]);
    }
}
struct fp_scope {
    unsigned old = __builtin_ia32_stmxcsr();
    fp_scope() noexcept { __builtin_ia32_ldmxcsr((old & ~0x6000u) | 0x8040u); }
    ~fp_scope() { __builtin_ia32_ldmxcsr(old); }
    fp_scope(const fp_scope &) = delete;
};
}
