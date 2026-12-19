export module madi_features;
import madi;
import madi_tests.faults;

export namespace checks::features {
enum class Color { red, green, blue };
struct Snapshot {
    int tick, unused;
    bool operator==(const Snapshot &) const = default;
};
struct Bits {
    unsigned live : 1;
};
inline bool flag(const char *name) { return std::getenv(name) != nullptr; }

[[=madi::Suite{"Features", "decompose"}, =madi::tag{"feature"}]] void decompose() {
    int n = 0, calls = 0;
    madi::EXPECT!(++n == 1); // each operand evaluated exactly once
    madi::EXPECT!(n == 1);
    Bits bits{1};
    madi::EXPECT!(bits.live == 1u);
    madi::EXPECT!(true || ++n == 2); // && and || are not decomposed: short-circuit kept
    madi::EXPECT!(n == 1);
    if (flag("MADI_TEST_VALUES")) {
        madi::EXPECT!(n + 1 == 42);
        std::string text = "abc";
        madi::EXPECT!(text == std::string_view("ab\"d"));
        madi::EXPECT!(Snapshot{3, 4} == Snapshot{1, 2});
        madi::EXPECT!(Color::red == Color::blue);
        madi::EXPECT!(++calls == 5);
        madi::EXPECT!(calls == 1);
        std::vector<int> v{1, 2, 3};
        madi::EXPECT!(v == std::vector<int>{1, 2});
        std::optional<int> missing;
        madi::EXPECT!(missing == std::optional<int>{7});
    }
}

[[=madi::Suite{"Features", "require"}, =madi::tag{"feature"}]] void require() {
    madi::REQUIRE!(2 + 2 == 4);
    if (flag("MADI_TEST_VALUES")) {
        madi::REQUIRE!(2 + 2 == 5);
        std::cerr << "after REQUIRE\n";
    }
}

[[=madi::Suite{"Features", "match"}, =madi::tag{"feature"}]] void matches() {
    std::variant<int, Snapshot> frame{Snapshot{122, 0}};
    madi::EXPECT_MATCH!(frame, {Snapshot: [auto tick, _]});
    std::expected<int, std::errc> opened = std::unexpected(std::errc::no_such_file_or_directory);
    madi::EXPECT_MATCH!(opened, {.error: std::errc::no_such_file_or_directory});
    if (flag("MADI_TEST_VALUES")) {
        madi::EXPECT_MATCH!(opened, {.value: _});
        madi::REQUIRE_MATCH!(frame, {int: _});
        std::cerr << "after REQUIRE_MATCH\n";
    }
}

struct Counter {
    static inline int constructed = 0, destroyed = 0;
    int value = 5;
    Counter() { ++constructed; }
    ~Counter() { ++destroyed; }
};
[[=madi::Suite{"Features", "fixture a"}, =madi::tag{"feature"}]] void fixture_a(Counter &c) {
    madi::EXPECT!(c.value == 5);
    madi::EXPECT!(Counter::constructed == Counter::destroyed + 1);
    c.value = 9; // the next case gets a fresh fixture
}
[[=madi::Suite{"Features", "fixture b"}, =madi::tag{"feature"}]] void fixture_b(Counter &c) {
    madi::EXPECT!(c.value == 5);
    madi::EXPECT!(Counter::constructed == Counter::destroyed + 1);
}
struct [[=madi::shared]] Pool {
    static inline int constructed = 0;
    int uses = 0;
    Pool() { ++constructed; }
};
[[=madi::Suite{"Features", "shared a"}, =madi::tag{"feature"}]] void shared_a(Pool &p) {
    ++p.uses;
    madi::EXPECT!(Pool::constructed == 1);
}
[[=madi::Suite{"Features", "shared b"}, =madi::tag{"feature"}]] void shared_b(Pool &p) {
    ++p.uses;
    madi::EXPECT!(Pool::constructed == 1);
}

[[=madi::Suite{"Features", "add"}, =madi::tag{"feature"},
  =madi::cases{std::array{std::tuple{1, 2, 3}, std::tuple{-4, 4, 0}}}]]
void add(int a, int b, int sum) {
    madi::EXPECT!(a + b == sum);
}
[[=madi::Suite{"Features", "positive"}, =madi::tag{"feature"}, =madi::cases{std::array{1, 7}}]]
void positive(int x) {
    madi::EXPECT!(x > 0);
}

template <class T>
[[=madi::Suite{"Features", "width"}, =madi::tag{"feature"}, =madi::types{^^int, ^^short}]]
void width() { madi::EXPECT!(sizeof(T) <= 4u); }

[[=madi::Suite{"Features", "constant"}, =madi::tag{"feature"}, =madi::constant]] constexpr void constant_math() {
    int x = 6;
    madi::EXPECT!(x * 7 == 42);
}

constexpr int sum_to(int n) {
    int s = 0;
    for (int i = 1; i <= n; ++i)
        s += i;
    return s;
}
[[=madi::Suite{"Features", "effects"}, =madi::tag{"feature"}, =madi::forbid{madi::allocate, madi::io, madi::blocking}]]
void effects() {
    madi::EXPECT_EFFECTS!(sum_to(9), madi::forbid{madi::allocate, madi::io, madi::throws, madi::unknown});
    madi::EXPECT!(sum_to(9) == 45);
}

[[=madi::Suite{"Features", "fault"}, =madi::tag{"feature"}, =madi::expect_fault{0xC0000005u}]] void faults() {
    native_fault_for_test();
}
[[=madi::Suite{"Features", "exit"}, =madi::tag{"feature"}, =madi::expect_exit{3}]] void exits() {
    std::exit(3);
}
[[=madi::Suite{"Features", "wrong death"}, =madi::tag{"feature"}, =madi::expect_exit{4}]] void wrong_death() {
    if (flag("MADI_TEST_DEATHS"))
        return;
    std::exit(4);
}
[[=madi::Suite{"Features", "timeout"}, =madi::tag{"feature"}, =madi::timeout{3000}]] void slow() {
    if (flag("MADI_TEST_TIMEOUT"))
        std::this_thread::sleep_for(std::chrono::seconds(30));
}

int checked(int x) pre(x > 0) { return x; }
[[=madi::Suite{"Features", "contract"}, =madi::tag{"feature"}]] void contract() {
    if (flag("MADI_TEST_CONTRACT"))
        madi::EXPECT!(checked(-1) == -1);
}

[[=madi::Suite{"Features", "overflow"}, =madi::tag{"feature"}]] void overflow() {
    if (!flag("MADI_TEST_OVERFLOW"))
        return;
    auto flood = [] {
        for (int i = 0; i < 2500; ++i)
            madi::EXPECT!(i < 0);
    };
    std::jthread a(flood), b(flood);
}
}
