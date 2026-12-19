export module ibuki:math;
import std;
import hoshino;

export namespace ibuki {
// A padding-free float triple that any [[=...::wire]] family accepts (hoshino::wire_record).
struct [[=hoshino::wire_record{}]] vec3 {
    float x, y, z;
    bool operator==(const vec3 &) const = default;
};
constexpr vec3 operator+(vec3 a, vec3 b) noexcept { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
constexpr vec3 operator-(vec3 a, vec3 b) noexcept { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
constexpr vec3 operator*(vec3 a, float b) noexcept { return {a.x * b, a.y * b, a.z * b}; }
constexpr float dot(vec3 a, vec3 b) noexcept { return a.x * b.x + a.y * b.y + a.z * b.z; }
constexpr float squared(vec3 a) noexcept { return dot(a, a); }
constexpr vec3 operator-(vec3 a) noexcept { return {-a.x, -a.y, -a.z}; }
constexpr vec3 &operator*=(vec3 &a, float scale) noexcept { return a = a * scale; }
inline float length(vec3 a) noexcept { return std::sqrt(squared(a)); }
inline vec3 normalized(vec3 a) noexcept {
    const float d = squared(a);
    return d > 0 ? a * (1.f / std::sqrt(d)) : vec3{};
}
constexpr vec3 lerp(vec3 a, vec3 b, float t) noexcept { return a + (b - a) * t; }
constexpr float deg_to_rad(float angle) noexcept { return angle * (std::numbers::pi_v<float> / 180.f); }
constexpr vec3 cross(vec3 a, vec3 b) noexcept {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline bool finite(vec3 v) noexcept { return hoshino::reflection::all_finite(v); }

// x, y, z, w: the layout shaders and push constants read.
using quat = std::array<float, 4>;
constexpr quat mul(quat a, quat b) noexcept {
    return {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
            a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
            a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
            a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
}
inline quat axis_angle(vec3 axis, float radians) noexcept {
    float half = radians * .5f;
    float scale = std::sin(half) / std::sqrt(axis.x * axis.x + axis.y * axis.y + axis.z * axis.z);
    return {axis.x * scale, axis.y * scale, axis.z * scale, std::cos(half)};
}

// Right, down and depth rows of a camera rotated about Z (yaw), then Y (roll), then X (pitch).
struct basis3 {
    vec3 right, down, depth;
    static basis3 from_zyx(float yaw, float roll, float pitch) noexcept {
        float a = std::cos(yaw), b = std::sin(yaw);
        float c = std::cos(roll), d = std::sin(roll);
        float e = std::cos(pitch), f = std::sin(pitch);
        return {{a * c, -b * c, d},
                {b * e + a * d * f, a * e - b * d * f, -c * f},
                {b * f - a * d * e, a * f + b * d * e, c * e}};
    }
};

// Degrees into [0, 360) by whole turns, for inputs within a few revolutions.
inline float wrap_degrees(float angle) noexcept {
    while (angle < 0) angle += 360.f;
    while (angle >= 360.f) angle -= 360.f;
    return angle;
}
// The signed difference of two angles in degrees, taken the short way round.
constexpr float shortest_arc(float delta) noexcept {
    return delta > 180 ? delta - 360 : delta < -180 ? delta + 360 : delta;
}
}
