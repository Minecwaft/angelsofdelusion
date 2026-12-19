// expect-error: duplicate madi suite and test name
import madi;
namespace a { [[=madi::Suite{"same", "name"}]] void first() {} }
namespace b { [[=madi::Suite{"same", "name"}]] void second() {} }
consteval { madi::build_runner(); }
