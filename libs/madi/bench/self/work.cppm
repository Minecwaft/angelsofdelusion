export module madi_bench_self.work;
import std;

export namespace bench {
using u64 = std::uint64_t;
// Hex of `count` bytes. The checksum strings are built once per process, after timing.
inline std::string bytes(const void *memory, std::size_t count) {
    constexpr char digits[] = "0123456789abcdef";
    auto p = static_cast<const unsigned char *>(memory);
    std::string result;
    result.reserve(2 * count);
    for (std::size_t i = 0; i < count; ++i) {
        result += digits[p[i] >> 4];
        result += digits[p[i] & 15];
    }
    return result;
}

struct minimal {
    static constexpr std::string_view name = "minimal";
    static constexpr unsigned iterations = 1u << 20, epochs = 32, batch = 1;
    u64 value;
    void operator()() {
        ++value;
        asm volatile("" : "+r"(value));
    }
    std::string output() const { return std::to_string(value); }
};
struct dependent {
    static constexpr std::string_view name = "dependent";
    static constexpr unsigned iterations = 1u << 17, epochs = 48, batch = 1;
    u64 value;
    void operator()() {
        value ^= value << 13;
        value ^= value >> 7;
        value ^= value << 17;
    }
    std::string output() const { return std::to_string(value); }
};
constexpr std::array<char, 128> input(u64 seed) {
    std::array<char, 128> text{};
    for (auto &c : text) {
        seed = seed * 6364136223846793005ULL + 1;
        c = char(32 + ((seed >> 32) % 95));
    }
    return text;
}
struct string_copy {
    static constexpr std::string_view name = "string-copy";
    static constexpr unsigned iterations = 32768, epochs = 64, batch = 1;
    u64 value;
    std::array<char, 128> source = input(value);
    std::array<char, 64> dest{};
    void operator()() {
        ++value;
        std::memcpy(dest.data(), source.data() + (value & 31), 32 + (value & 31));
        asm volatile("" : : "m"(dest) : "memory");
    }
    std::string output() const { return std::to_string(value) + ":" + bytes(dest.data(), dest.size()); }
};
struct producer {
    static constexpr std::string_view name = "producer-copy";
    static constexpr unsigned iterations = 1024, epochs = 1024, batch = 1;
    struct record {
        u64 sequence;
        std::array<char, 56> text;
    };
    static_assert(sizeof(record) == 64);
    u64 value;
    std::array<char, 128> source = input(value);
    alignas(64) std::array<record, iterations> ring{};
    alignas(64) std::atomic<u64> published{};
    void operator()() {
        auto &slot = ring[value & (iterations - 1)];
        slot.sequence = value;
        std::memcpy(slot.text.data(), source.data() + (value & 15), 25 + (value & 31));
        published.store(++value, std::memory_order_release);
    }
    std::string output() const { return std::to_string(published.load()) + ":" + bytes(ring.data(), sizeof(ring)); }
};
struct scan {
    static constexpr std::string_view name = "batch-scan";
    static constexpr unsigned iterations = 4096, epochs = 64, batch = 256;
    struct pair {
        unsigned actual, expected;
    };
    std::array<pair, batch> data{};
    u64 failures{};
    explicit scan(u64 seed) {
        for (unsigned i = 0; i < batch; ++i) {
            unsigned v = static_cast<unsigned>(seed) + i;
            data[i] = {v, v + (i == (seed % batch))};
        }
    }
    void operator()() {
        asm volatile("" : : "m"(data) : "memory");
        for (auto p : data)
            failures += p.actual != p.expected;
    }
    std::string output() const { return std::to_string(failures); }
};

inline constexpr std::array workloads{minimal::name, dependent::name, string_copy::name, producer::name, scan::name};

struct observation {
    std::uint64_t calls;
    unsigned batch, epochs;
    double ns, mad;
    std::string output;
};
template <class Work, class Harness> std::optional<observation> time_work(u64 seed) {
    Harness harness(Work::iterations, Work::batch);
    {
        Work warm{seed};
        harness.run(warm);
        asm volatile("" : : "m"(warm) : "memory");
    }
    Work work{seed};
    std::array<double, Work::epochs> samples{};
    for (auto &sample : samples) {
        sample = harness.run(work);
        if (!(sample > 0.0) || !std::isfinite(sample))
            return std::nullopt;
    }
    auto median = [&] {
        std::ranges::sort(samples);
        return (samples[(samples.size() - 1) / 2] + samples[samples.size() / 2]) * 0.5;
    };
    const double ns = median();
    for (auto &sample : samples)
        sample = std::abs(sample - ns);
    return observation{u64(Work::iterations) * Work::epochs, Work::batch, Work::epochs, ns, median(), work.output()};
}
template <class Harness> std::optional<observation> dispatch(std::string_view name, u64 seed) {
    if (name == minimal::name)
        return time_work<minimal, Harness>(seed);
    if (name == dependent::name)
        return time_work<dependent, Harness>(seed);
    if (name == string_copy::name)
        return time_work<string_copy, Harness>(seed);
    if (name == producer::name)
        return time_work<producer, Harness>(seed);
    if (name == scan::name)
        return time_work<scan, Harness>(seed);
    return std::nullopt;
}
}
