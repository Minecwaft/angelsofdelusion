export module miyako.flow_reference;
import std;
import ibuki;
export namespace flow_reference {
using ibuki::flow_detail::Scale;
inline void sample_scalar(const std::uint32_t *grid, int w, int h, Scale scale, const float *px,
                          const float *py, float *vx, float *vy, std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
        const float x = px[i] * scale.inverse, y = py[i] * scale.inverse;
        std::uint32_t p = 0;
        if (scale.inverse > 0 && px[i] >= 0 && py[i] >= 0 && x < 0x1p31f && y < 0x1p31f) {
            const int ix = static_cast<int>(x), iy = static_cast<int>(y);
            if (ix < w && iy < h)
                p = grid[iy * w + ix];
        }
        vx[i] = static_cast<float>(static_cast<std::int16_t>(p)) * scale.velocity;
        vy[i] = static_cast<float>(static_cast<std::int16_t>(p >> 16)) * scale.velocity;
    }
}
}
