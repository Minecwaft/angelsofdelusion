export module norma.bench;
import std;
import norma;
import norma.mpeg2;
import madi.bench;

export namespace bench {
using namespace norma;
struct video_fixture {
    static constexpr unsigned w = 640, h = 448;
    std::vector<std::uint8_t> y = noise(w * h + 64 * w), u = noise(w * h / 4 + 64 * w), v = noise(w * h / 4 + 64 * w);
    std::vector<std::uint8_t> out = std::vector<std::uint8_t>(w * h * 4), dst = std::vector<std::uint8_t>(w * h);
    std::array<std::array<std::int16_t, 64>, 64> blocks{};
    video_fixture() {
        unsigned seed = 1;
        for (auto &b : blocks)
            for (int n = 0; n < 3; ++n) {
                seed = seed * 1664525u + 1013904223u;
                b[(seed >> 8) % 24] = std::int16_t(int(seed >> 20) % 512 - 256);
            }
    }
    static std::vector<std::uint8_t> noise(std::size_t n) {
        std::vector<std::uint8_t> b(n);
        unsigned seed = 7;
        for (auto &x : b)
            x = std::uint8_t((seed = seed * 1664525u + 1013904223u) >> 24);
        return b;
    }
    mpeg2::kernels::planes planes() const { return {y.data(), u.data(), v.data(), w, w / 2, w, h, true}; }
};
[[=madi::bench::Benchmark{"norma", "mpeg2_idct"}]] void mpeg2_idct(video_fixture &f) {
    for (unsigned i = 0; i < 64; ++i)
        mpeg2::kernels::idct_add(f.blocks[i].data(), f.dst.data() + 8 * i, 640, 0x07);
    madi::bench::do_not_optimize!(f.dst);
}
[[=madi::bench::Benchmark{"norma", "mpeg2_idct_scalar"}]] void mpeg2_idct_scalar(video_fixture &f) {
    for (unsigned i = 0; i < 64; ++i)
        mpeg2::kernels::ref_idct_add(f.blocks[i].data(), f.dst.data() + 8 * i, 640);
    madi::bench::do_not_optimize!(f.dst);
}
[[=madi::bench::Benchmark{"norma", "mpeg2_predict"}]] void mpeg2_predict(video_fixture &f) {
    for (unsigned i = 0; i < 40; ++i)
        mpeg2::kernels::predict(f.dst.data() + 16 * i, 640, f.y.data() + 16 * i + 3, 640, 16, 16, 1, 1, i & 1);
    madi::bench::do_not_optimize!(f.dst);
}
[[=madi::bench::Benchmark{"norma", "mpeg2_predict_scalar"}]] void mpeg2_predict_scalar(video_fixture &f) {
    for (unsigned i = 0; i < 40; ++i)
        mpeg2::kernels::ref_predict(f.dst.data() + 16 * i, 640, f.y.data() + 16 * i + 3, 640, 16, 16, 1, 1, i & 1);
    madi::bench::do_not_optimize!(f.dst);
}
[[=madi::bench::Benchmark{"norma", "mpeg2_rgba"}]] void mpeg2_rgba(video_fixture &f) {
    mpeg2::kernels::to_rgba(f.planes(), f.out.data());
    madi::bench::do_not_optimize!(f.out);
}
[[=madi::bench::Benchmark{"norma", "mpeg2_rgba_scalar"}]] void mpeg2_rgba_scalar(video_fixture &f) {
    mpeg2::kernels::ref_to_rgba(f.planes(), f.out.data());
    madi::bench::do_not_optimize!(f.out);
}
[[=madi::bench::Benchmark{"norma", "mpeg2_start"}]] void mpeg2_start(video_fixture &f) {
    auto r = mpeg2::kernels::find_start(f.out.data(), f.out.size(), 0);
    madi::bench::do_not_optimize!(r);
}
[[=madi::bench::Benchmark{"norma", "mpeg2_start_scalar"}]] void mpeg2_start_scalar(video_fixture &f) {
    auto r = mpeg2::kernels::ref_find_start(f.out.data(), f.out.size(), 0);
    madi::bench::do_not_optimize!(r);
}
}
