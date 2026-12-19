export module aria_tests.affine;
import std;
import reisa;
import madi;
import madi.bench;
import aria;
import ibuki;
import aria_extraction;

export namespace aria_tests::affine_cases {
using namespace extraction;
[[=madi::Suite{"affine", "scalar and SIMD parity including tails and antipodes"}]] void parity() {
    using namespace ibuki::affine;
    unsigned seed = 841;
    auto random = [&]() {
        seed = 1664525u * seed + 1013904223u;
        return float(seed >> 8) / 8388608.f - 1.f;
    };
    for (unsigned n = 0; n <= 16; ++n)
        for (unsigned run = 0; run < 32; ++run) {
            float a[10][16]{}, b[10][16]{};
            columns left{}, right{};
            unsigned flags[16]{};
            std::byte *dst[16]{};
            instance rows[17]{};
            for (unsigned j = 0; j < 10; ++j) {
                left.field[j] = a[j];
                right.field[j] = b[j];
            }
            float alpha = run % 4 == 0 ? 0.f : run % 4 == 1 ? 1.f : .5f;
            matrix ref[16]{};
            for (unsigned i = 0; i < n; ++i) {
                std::array<float, 10> x{}, y{};
                for (unsigned j = 0; j < 10; ++j) {
                    x[j] = a[j][i] = run == 0 ? 0.f : random();
                    y[j] = b[j][i] = run == 0 ? 0.f : run == 1 ? -x[j] : random();
                }
                if (run == 2) {
                    for (unsigned j = 3; j <= 6; ++j)
                        y[j] = b[j][i] = -x[j] + 1e-6f;
                }
                if (run == 3 || run == 4) {
                    x[0] = a[0][i] = std::numeric_limits<float>::max();
                    y[0] = b[0][i] = run == 3 ? -x[0] : std::numeric_limits<float>::infinity();
                    x[5] = a[5][i] = 1e30f;
                }
                flags[i] = unsigned(i % 5 == 0 && run != 4);
                if (run == 6 && i % 3 == 0) {
                    dst[i] = nullptr;
                    ref[i] = {};
                    continue;
                }
                dst[i] = reinterpret_cast<std::byte *>(&rows[i]);
                ref[i] = interpolate(std::bit_cast<pose>(x), std::bit_cast<pose>(y), flags[i] ? 1.f : alpha);
            }
            expand16(left, right, {flags, flags, flags}, alpha, dst, n);
            bool ok = rows[n].affine_rows == matrix{};
            for (unsigned i = 0; i < n; ++i)
                for (unsigned j = 0; j < 12; ++j)
                    ok &= std::abs(rows[i].affine_rows[j] - ref[i][j]) <= 1e-5f;
            madi::REQUIRE!(ok);
        }
}
[[=madi::Suite{"affine", "stable buckets and bounded extraction"}]] void packing() {
    auto w = make_world(33);
    madi::REQUIRE!(w);
    std::array<instance, 33> mem{};
    auto bytes = std::as_writable_bytes(std::span(mem));
    madi::EXPECT!(!extract(*w,.5f,bytes.first(bytes.size()-1)));
    advance(*w, 10, true);
    auto r = extract(*w, 0, bytes);
    madi::REQUIRE!(r&&r->total==33&&r->first[1]==7&&r->count[4]==6);
    std::array<instance, 33> other{};
    madi::REQUIRE!(extract_scalar(*w,0,std::as_writable_bytes(std::span(other))));
    for (unsigned i = 0; i < 33; ++i) {
        auto source = i;
        for (unsigned mesh = 0; mesh < meshes; ++mesh)
            if (i >= r->first[mesh] && i < r->first[mesh] + r->count[mesh])
                source = mesh + meshes * (i - r->first[mesh]);
        madi::REQUIRE!(mem[i].color == (0xff000000u | ((source + 1) * 0x918d65u)));
        madi::REQUIRE!(other[i].color==mem[i].color&&other[i].material==mem[i].material&&other[i].flags==mem[i].flags&&mem[i].reserved==0&&other[i].reserved==0);
        for (unsigned j = 0; j < 12; ++j)
            madi::REQUIRE!(std::abs(other[i].affine_rows[j]-mem[i].affine_rows[j])<1e-5f);
    }
    alignas(64) std::array<std::byte, sizeof(instance) * 33 + 1> shifted{};
    madi::EXPECT!(!extract(*w, 0, std::span(shifted).subspan(1)));
    w->query<reisa::write<visual>>().each([](visual &v) {
        if (v.mesh == 2)
            v.flags |= 2;
    });
    auto hidden = extract(*w, 0, std::as_writable_bytes(std::span(other)));
    madi::REQUIRE!(hidden && hidden->count[2]==0 && hidden->total==r->total-r->count[2]);
    w->query<reisa::write<visual>>().each([](visual &v) { v.flags &= ~2u; });
    auto prior = mem[0].affine_rows;
    bool ok = true;
    auto audit = madi::bench::count([&] {
        for (unsigned i = 0; i < 600; ++i)
            ok &= extract(*w, 1.f, bytes).has_value();
    });
    madi::EXPECT!(ok&&prior==mem[0].affine_rows&&audit&&audit->allocations_tracked&&!audit->allocations);
}
}
