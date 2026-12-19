import std;
import madi_work;
import madi;
namespace perf {
[[=madi::Suite{"micro"}]] void scalar() {
    work::profile([](const work::pair* v, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) madi::EXPECT!(static_cast<bool>(v[i].actual == v[i].expected));
    });
}
}
consteval { madi::build_runner(); }
