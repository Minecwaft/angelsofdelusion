export module ibuki_tests.math;
import std;
import hoshino;
import ibuki;
import madi;

export namespace ibuki_tests {
using namespace ibuki;
static_assert(dot(vec3{1, 2, 3}, vec3{4, 5, 6}) == 32 && cross(vec3{1, 0, 0}, vec3{0, 1, 0}) == vec3{0, 0, 1});
static_assert(mul(quat{0, 0, 0, 1}, quat{.5f, .5f, .5f, .5f}) == quat{.5f, .5f, .5f, .5f});
static_assert(shortest_arc(350) == -10 && shortest_arc(-190) == 170 && cell_hash(3, 4) == cell_hash(3, 4, 0));
static_assert(hoshino::wire_violation(^^vec3, {.marker = ^^hoshino::big_endian}).empty());

[[=madi::Suite{"math", "rotations, bases and angles"}]] void rotations() {
    const float quarter = std::numbers::pi_v<float> / 2;
    auto q = axis_angle({0, 0, 2}, quarter);
    madi::EXPECT!(std::abs(q[2] - std::sqrt(.5f)) < 1e-6f && std::abs(q[3] - std::sqrt(.5f)) < 1e-6f);
    auto twice = mul(q, q);
    madi::EXPECT!(std::abs(twice[2] - 1) < 1e-6f && std::abs(twice[3]) < 1e-6f);
    auto b = basis3::from_zyx(0, 0, 0);
    madi::EXPECT!(b.right == vec3{1, -0.f, 0} && b.down == vec3{0, 1, -0.f} && b.depth == vec3{0, 0, 1});
    madi::EXPECT!(wrap_degrees(-30) == 330 && wrap_degrees(725) == 5);
}
[[=madi::Suite{"math", "pose interpolation endpoints and short arc"}]] void poses() {
    affine::pose a{1, 2, 3, 0, 0, 0, 1, 1, 1, 1}, b{3, 2, 1, 0, 0, 0, -1, 2, 2, 2};
    auto start = affine::interpolate(a, b, 0), end = affine::interpolate(a, b, 1);
    madi::EXPECT!(start == affine::expand(a) && end[3] == 3 && end[0] == 2);
}
struct id {
    std::uint32_t slot, gen;
    std::size_t index() const { return slot; }
    std::uint64_t generation() const { return gen; }
    bool is_null() const { return !gen; }
    auto operator<=>(const id &) const = default;
};
[[=madi::Suite{"collision", "overlaps and separation over a custom id"}]] void collision() {
    std::array<bounds3<id>, 3> boxes{{{{0, 1}, {0, 0, 0}, {2, 2, 2}}, {{1, 1}, {1, 1, 1}, {3, 3, 3}}, {{2, 1}, {9, 9, 9}, {9, 9, 9}}}};
    std::array<overlap_pair<id>, 4> pairs{};
    auto n = overlaps3<id>(boxes, pairs);
    madi::REQUIRE!(n == 1u);
    madi::EXPECT!(pairs[0].a.slot == 0 && pairs[0].b.slot == 1);
    boxes[2].id = {0, 2};
    madi::EXPECT!(overlaps3<id>(boxes, pairs) == std::unexpected(error::already_present));
    std::array<neighbor3<id>, 2> crowd{{{{0, 1}, {0, 0, 0}}, {{1, 1}, {4, 0, 0}}}};
    auto push = separation<id>(crowd[0], crowd);
    madi::REQUIRE!(push.has_value());
    madi::EXPECT!((*push)[0] < 0);
}
}
