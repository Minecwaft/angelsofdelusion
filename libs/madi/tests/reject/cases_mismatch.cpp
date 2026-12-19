// expect-error: madi::cases rows do not match
import madi;
[[=madi::Suite{"invalid", "cases"}, =madi::cases{std::array{std::tuple{1, 2}}}]] void add(int a, int b, int c) {
    madi::EXPECT!(a + b == c);
}
consteval { madi::build_runner(); }
