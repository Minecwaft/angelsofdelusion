export module aria_extraction;
import std;
import hoshino;
import reisa;
import aria;
import ibuki;

export namespace extraction {
using namespace aria;
namespace affine = ibuki::affine;
struct [[=reisa::soa{}]] transform {
    float x, y, z, qx, qy, qz, qw, sx, sy, sz;
};
struct [[=reisa::soa{}]] previous {
    float x, y, z, qx, qy, qz, qw, sx, sy, sz;
};
struct [[=reisa::soa{}]] visual {
    unsigned mesh, material, color, flags;
};
using world = reisa::world<reisa::schema<transform, previous, visual>>;
struct alignas(64) instance {
    affine::matrix affine_rows;
    unsigned material, color, flags, reserved;
};
static_assert(sizeof(instance) == 64 && alignof(instance) == 64);
inline constexpr unsigned meshes = 5;
struct buckets {
    unsigned count[meshes]{}, first[meshes]{}, total{};
};
inline reisa::result<world> make_world(unsigned n, reisa::trace_ref trace = {}) {
    auto w = world::open({.capacity = n, .max_tables = 2, .trace = trace})??;
    auto side = unsigned(std::ceil(std::sqrt(float(n))));
    for (unsigned i = 0; i < n; ++i) {
        float x = (float(i % side) - .5f * (side - 1)) * 2, y = (float(i / side) - .5f * (side - 1)) * 2;
        transform t{x, y, 0, 0, 0, 0, 1, .8f, .8f, .8f};
        w.spawn(t, std::bit_cast<previous>(t), visual{i % meshes, i % 3, 0xff000000u | ((i + 1) * 0x918d65u), 1})
            ??;
    }
    return w;
}
[[=hoshino::hot]] inline void advance(world &w, unsigned tick, bool snap = false) noexcept {
    float a = std::sin(tick * .0125f), b = std::cos(tick * .0125f);
    w.query<reisa::write<previous>, reisa::write<transform>, reisa::write<visual>>().each_chunk(
        [&](auto p, auto t, auto v, unsigned n) noexcept {
            for (unsigned i = 0; i < n; ++i) {
                p.x[i] = t.x[i];
                p.y[i] = t.y[i];
                p.z[i] = t.z[i];
                p.sx[i] = t.sx[i];
                p.sy[i] = t.sy[i];
                p.sz[i] = t.sz[i];
                p.qx[i] = t.qx[i];
                p.qy[i] = t.qy[i];
                p.qz[i] = t.qz[i];
                p.qw[i] = t.qw[i];
                t.qy[i] = a;
                t.qw[i] = b;
                v.flags[i] = unsigned(snap);
                if (snap) {
                    p.qy[i] = a;
                    p.qw[i] = b;
                }
            }
        });
}
template <class Kernel>
[[=hoshino::hot]] inline result<buckets> pack(world &w, float alpha, std::span<std::byte> out,
                                              Kernel kernel) noexcept {
    buckets r{};
    bool bad = false;
    w.query<reisa::read<transform>, reisa::read<previous>, reisa::read<visual>>().each_chunk(
        [&](auto, auto, auto v, unsigned n) noexcept {
            for (unsigned i = 0; i < n; ++i) {
                if (v.flags[i] & 2)
                    continue;
                if (v.mesh[i] >= meshes || v.material[i] >= 3) {
                    bad = true;
                    continue;
                }
                ++r.count[v.mesh[i]];
                ++r.total;
            }
        });
    if (bad)
        return fail(error::argument, 0, "invalid render bucket");
    if (r.total > out.size() / sizeof(instance))
        return fail(error::capacity, 0, "instance stream");
    unsigned cursor[meshes]{};
    for (unsigned i = 1; i < meshes; ++i)
        cursor[i] = r.first[i] = r.first[i - 1] + r.count[i - 1];
    w.query<reisa::read<transform>, reisa::read<previous>, reisa::read<visual>>().each_chunk(
        [&](auto t, auto p, auto v, unsigned n) noexcept {
            kernel(p, t, v, n, alpha, [&](unsigned i) noexcept -> std::byte * {
                if (v.flags[i] & 2)
                    return nullptr;
                return out.data() + sizeof(instance) * cursor[v.mesh[i]]++;
            });
        });
    return r;
}
[[=hoshino::hot]] inline aria::result<buckets> extract(world &w, float alpha,
                                                            std::span<std::byte> out) noexcept {
    if (reinterpret_cast<std::uintptr_t>(out.data()) % alignof(instance))
        return aria::fail(aria::error::argument, 0, "unaligned instance output");
    return pack(w, alpha, out, [](auto p, auto t, auto v, unsigned n, float a, auto write) noexcept {
        for (unsigned i = 0; i < n; i += 16) {
            auto view = [&](auto data) {
                return ibuki::affine::columns{{&data.x[i], &data.y[i], &data.z[i], &data.qx[i], &data.qy[i],
                                              &data.qz[i], &data.qw[i], &data.sx[i], &data.sy[i], &data.sz[i]}};
            };
            unsigned count = std::min(16u, n - i);
            std::byte *dst[16];
            for (unsigned j = 0; j < count; ++j)
                dst[j] = write(i + j);
            ibuki::affine::expand16(view(p), view(t), {&v.material[i], &v.color[i], &v.flags[i]}, a, dst, count);
        }
    });
}

template <class T> inline affine::pose read_pose(const T &t, unsigned i) noexcept {
    return {t.x[i], t.y[i], t.z[i], t.qx[i], t.qy[i], t.qz[i], t.qw[i], t.sx[i], t.sy[i], t.sz[i]};
}
[[=hoshino::hot]] inline result<buckets> extract_scalar(world &w, float alpha, std::span<std::byte> out) noexcept {
    return pack(w, alpha, out, [](auto p, auto t, auto v, unsigned n, float a, auto write) noexcept {
        for (unsigned i = 0; i < n; ++i)
            if (auto dst = write(i)) {
                instance value{affine::interpolate(read_pose(p, i), read_pose(t, i), (v.flags[i] & 1) ? 1.f : a),
                               v.material[i], v.color[i], v.flags[i], 0};
                std::memcpy(dst, &value, sizeof(value));
            }
    });
}
}
