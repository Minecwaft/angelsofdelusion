export module madi_cases;
import madi;
import madi_tests.faults;

export namespace checks::net {
struct Snapshot { int tick, unused; };
[[=madi::Suite{"Network", "Rollback"}]] void rollback() {
    std::variant<int, Snapshot> frame{Snapshot{122, 0}};
    if (std::getenv("MADI_TEST_FAILURES")) frame = Snapshot{32, 0};
    madi::EXPECT!(match(frame) {
        case {Snapshot: [auto tick, _]} if (tick > 100) => true;
        case _ => false;
    });
}
[[=madi::Suite{"General", "evaluation"}]] void evaluation() {
    if (std::getenv("MADI_TEST_FAULT")) native_fault_for_test();
    int n = 0;
    madi::EXPECT!(++n == 1);
    madi::EXPECT!(true || ++n == 2);
    madi::EXPECT!(n == 1);
    struct Bits { unsigned live : 1; } bits{1};
    struct Ready {
        Ready() = default;
        Ready(const Ready&) = delete;
        explicit operator bool() & { return true; }
    } ready;
    madi::EXPECT!(bits.live);
    madi::EXPECT!(ready);
    if (std::getenv("MADI_TEST_FAILURES")) {
        madi::EXPECT!(n  /* spelling */ ==  9);
        madi::EXPECT!((n ==
            42));
        std::println("continued after EXPECT"); // stdout: verify.ps1 checks the case kept running
    }
}
[[=madi::Suite{"General", "exception"}]] void throwing() {
    if (std::getenv("MADI_TEST_COMBINED")) {
        madi::EXPECT!(false);
        throw std::runtime_error("after a failed assertion");
    }
    if (std::getenv("MADI_TEST_FAILURES")) throw std::runtime_error("owned exception text");
    if (std::getenv("MADI_TEST_LARGE")) throw std::runtime_error(std::string(150000, 'x'));
}
[[=madi::Suite{"General", "unknown"}]] void unknown() {
    if (std::getenv("MADI_TEST_FAILURES")) throw 7;
}
[[=madi::Suite{"General", "workers"}]] void workers() {
    if (!std::getenv("MADI_TEST_BURST")) return;
    auto flood = [] { for (int i=0; i<1200; ++i) madi::EXPECT!(i < 0); };
    std::jthread a(flood), b(flood);
    flood();
}
}
namespace checks { [[=madi::Suite{"Hidden"}]] void invisible() {} }
