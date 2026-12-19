import std;
import madi;
import madi_work;

namespace perf {
consteval {
    using namespace std::meta;
    for (unsigned i=0;i<work::cases;++i) {
        auto name=id("case_", i/1000, i/100%10, i/10%10, i%10);
        auto n=reflect_constant(i);
        queue_injection(^^{
            [[=madi::Suite{"perf"}]] void $name() {
                auto v=work::sample($n);
                madi::EXPECT!(v.actual == v.expected);
                work::record($n,v.actual);
            }
        });
    }
}
}
consteval { madi::build_runner(); }
