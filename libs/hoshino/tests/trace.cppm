export module hoshino_tests.trace;
import std;
import hoshino;
import madi;

namespace hoshino_tests::trace {
enum class kind : std::uint8_t {
    started [[=hoshino::trace_info{hoshino::trace_level::info, "started"}]],
    overflow [[=hoshino::trace_info{hoshino::trace_level::warning, "a queue overflowed"}]],
};
struct event {
    kind kind;
    std::uint32_t value;
};
enum class plain : std::uint8_t { a, b };
static_assert(hoshino::trace_kind<kind> && !hoshino::trace_kind<plain>);
static_assert(hoshino::trace_event<event>);
static_assert(hoshino::message(kind::overflow) == "a queue overflowed");
static_assert(hoshino::level_of(kind::started) == hoshino::trace_level::info);

struct recorder {
    std::array<event, 4> seen{};
    std::uint32_t count = 0;
    inline void on_trace(const event &e) noexcept {
        if (count < seen.size())
            seen[count] = e;
        ++count;
    }
};
}

export namespace hoshino_tests::trace {
[[=madi::Suite{"trace", "null and bound references"}]] void references() {
    const hoshino::trace_ref<event> none;
    madi::EXPECT!(!none);
    none.on_trace({kind::started, 1}); // does nothing
    recorder r;
    const auto ref = hoshino::trace_ref<event>::bind(r);
    madi::EXPECT!(static_cast<bool>(ref));
    ref.on_trace({kind::started, 1});
    ref.on_trace({kind::overflow, 7});
    madi::EXPECT!(r.count == 2 && r.seen[1].kind == kind::overflow && r.seen[1].value == 7);
}
}
