export module ibuki:affine;
import std;
import hoshino;

export namespace ibuki::affine {
struct pose {
    float x, y, z, qx, qy, qz, qw, sx, sy, sz;
};
using matrix = std::array<float, 12>;
inline matrix expand(pose p) noexcept {
    const auto [tx, ty, tz, x, y, z, w, a, b, c] = p;
    return {(1 - 2 * (y * y + z * z)) * a, 2 * (x * y - z * w) * b,       2 * (x * z + y * w) * c,       tx,
            2 * (x * y + z * w) * a,       (1 - 2 * (x * x + z * z)) * b, 2 * (y * z - x * w) * c,       ty,
            2 * (x * z - y * w) * a,       2 * (y * z + x * w) * b,       (1 - 2 * (x * x + y * y)) * c, tz};
}
[[=hoshino::hot]] inline matrix interpolate(pose a, pose b, float t) noexcept {
    t = t >= 0 ? std::min(t, 1.f) : 0;
    auto lerp = [t](float x, float y) {
        if (t == 0)
            return x;
        if (t == 1)
            return y;
        auto d = y - x;
        return std::isinf(d) ? x * (1 - t) + y * t : x + d * t;
    };
    float sign = a.qx * b.qx + a.qy * b.qy + a.qz * b.qz + a.qw * b.qw < 0 ? -1.f : 1.f;
    float x = lerp(a.qx, b.qx * sign), y = lerp(a.qy, b.qy * sign), z = lerp(a.qz, b.qz * sign),
          w = lerp(a.qw, b.qw * sign);
    float n = x * x + y * y + z * z + w * w;
    if (!(n > 1e-20f) || !std::isfinite(n)) {
        x = y = z = 0;
        w = n = 1;
    }
    auto k = 1.f / std::sqrt(n);
    return expand({lerp(a.x, b.x), lerp(a.y, b.y), lerp(a.z, b.z), x * k, y * k, z * k, w * k, lerp(a.sx, b.sx),
                   lerp(a.sy, b.sy), lerp(a.sz, b.sz)});
}
}
