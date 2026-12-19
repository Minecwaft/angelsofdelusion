// expect-error: duplicate madi suite and test name
import madi;
namespace a { [[=madi::Suite{"same", "rows"}, =madi::cases{std::array{1, 2}}]] void first(int) {} }
namespace b { [[=madi::Suite{"same", "rows"}, =madi::cases{std::array{1}}]] void second(int) {} }
consteval { madi::build_runner(); }
