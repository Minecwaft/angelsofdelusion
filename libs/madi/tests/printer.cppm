export module madi_printer_checks;
import madi;

namespace printer_checks {
enum class Mode { idle, ready };
struct Inner {
    int a;
    bool b;
};
struct Outer {
    Inner inner;
    Mode mode;
    const char *label;
};
struct Base {
    int base;
};
struct Derived : Base {
    int own;
};

template <class T> constexpr bool prints(const T &value, std::string_view expected) {
    char storage[256];
    madi::text_buffer out{storage, sizeof storage};
    madi::print(out, value);
    return out.view() == expected;
}
static_assert(prints(42, "42"));
static_assert(prints(-7, "-7"));
static_assert(prints(true, "true"));
static_assert(prints('x', "'x'"));
static_assert(prints(Mode::ready, "Mode::ready"));
static_assert(prints(static_cast<Mode>(9), "Mode(9)"));
static_assert(prints(std::string_view("a\"b\n"), "\"a\\\"b\\n\""));
static_assert(prints(Outer{{1, false}, Mode::idle, "x"}, "Outer{inner=Inner{a=1, b=false}, mode=Mode::idle, label=\"x\"}"));
static_assert(prints(Derived{{1}, 2}, "Derived{base=1, own=2}"));
static_assert(prints(std::optional<int>{}, "nullopt"));
static_assert(prints(std::optional<int>{3}, "optional(3)"));
static_assert(prints(std::expected<int, int>{std::unexpected(4)}, "error(4)"));
static_assert(prints(std::variant<int, bool>{true}, "index<1>(true)"));
static_assert(prints(std::array{1, 2, 3}, "[1, 2, 3]"));
static_assert(prints(std::tuple{1, Mode::idle}, "(1, Mode::idle)"));
static_assert(prints(nullptr, "nullptr"));
}
