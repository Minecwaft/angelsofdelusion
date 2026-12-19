import std;
import madi_work;

extern "C" int __real_main(int, char**);
extern "C" int __wrap_main(int argc, char** argv) {
    const auto entry = work::ticks();
    const char* raw = std::getenv("MADI_BENCH_SEED");
    const char* fault = std::getenv("MADI_BENCH_FAULT");
    work::prepare(raw ? unsigned(std::strtoul(raw, nullptr, 10)) : 1, fault != nullptr,
                  fault && std::strcmp(fault, "all") == 0);
    int code = __real_main(argc, argv);
    auto done = work::ticks();
    std::printf("OBS %lld %lld %lld %lld %u %llu\n", entry, work::first, work::last, done,
                work::completed, static_cast<unsigned long long>(work::checksum));
    return code;
}
