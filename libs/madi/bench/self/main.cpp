import std;
import madi.bench;
import madi_bench_self.work;
import madi_bench_self.system;

namespace bench {
std::optional<observation> native(std::string_view, u64);
}

namespace {
void help() {
    std::println("Usage: madi_bench_self --list | --case NAME");
    std::println("Example: madi_bench_self --case string-copy");
}
void print_result(const bench::observation &r) {
    std::println("{:>12.3f} ns/op  {:>6.2f}% MAD  {:>12.3g} ops/s  {} calls, {} epochs", r.ns, 100.0 * r.mad / r.ns,
                 1e9 / r.ns, r.calls, r.epochs);
}
}

int main(int argc, char **argv) {
    const std::string_view command = argc > 1 ? argv[1] : "--help";
    if (argc <= 2 && command == "--help") {
        help();
        return 0;
    }
    if (argc == 2 && command == "--list") {
        for (auto name : bench::workloads)
            std::println("{}", name);
        return 0;
    }
    if (argc != 3 || command != "--case") {
        help();
        return 2;
    }
    const std::string_view name = argv[2];
    if (std::ranges::find(bench::workloads, name) == bench::workloads.end()) {
        std::println(bench::system::errors(), "Unknown benchmark case '{}'. Use --list.", name);
        return 2;
    }

    constexpr bench::u64 seed = 17011;
    const bool pinned = bench::system::pin();
    const auto result = bench::native(name, seed);
    if (!result) {
        std::println(bench::system::errors(), "{}: measurement failed", name);
        return 1;
    }
    std::println("madi_bench_self / {}  |  {} operations/call  |  seed {}", name, result->batch, seed);
    if (pinned)
        std::println("Pinned to logical CPU {}", bench::system::current_cpu());
    print_result(*result);
}
