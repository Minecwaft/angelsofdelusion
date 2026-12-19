export module norma.test;
import std;
import norma;
import norma.mpeg2;
import madi;
import madi.bench;
export namespace norma_tests::test_mpeg2 {
using namespace norma;
namespace k = norma::mpeg2::kernels;
namespace tb = norma::mpeg2::tables;
using u8 = std::uint8_t;
using i16 = std::int16_t;

// Independent Annex B encoder and clause 7 reconstruction provide bit-exact reference pictures.

struct plane {
    int w = 0, h = 0;
    std::vector<u8> p;
    u8 at(int x, int y) const { return p[std::size_t(std::clamp(y, 0, h - 1) * w + std::clamp(x, 0, w - 1))]; }
};
struct frame {
    plane c[3];
};
frame blank(int w, int h) {
    frame f;
    f.c[0] = {w, h, std::vector<u8>(std::size_t(w * h))};
    f.c[1] = f.c[2] = {w / 2, h / 2, std::vector<u8>(std::size_t(w * h / 4))};
    return f;
}
struct coeff {
    int run, level;
};
using coeffs = std::vector<coeff>;

struct encoder {
    std::vector<std::byte> out;
    unsigned acc = 0, used = 0;
    bool ok = true;
    int width, height, mbw;
    char type = 'I';
    int qcode = 8, dc[3]{}, pmv[2][2]{}, last_flags = 0, pending_skip = 0, address = -1;
    frame cur, *fwd = nullptr, *bwd = nullptr;
    std::minstd_rand rng{12345};

    encoder(int w, int h) : width(w), height(h), mbw(w / 16) {}
    int rand(int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); }

    void bit(unsigned b) {
        acc = acc << 1 | (b & 1);
        if (++used == 8) {
            out.push_back(std::byte(acc));
            acc = used = 0;
        }
    }
    void put(std::uint32_t v, unsigned n) {
        for (unsigned i = n; i--;)
            bit(v >> i);
    }
    void bits(const char *s) {
        for (; *s; ++s)
            if (*s != ' ')
                bit(unsigned(*s - '0'));
    }
    void align() {
        while (used)
            bit(0);
    }
    void start(u8 code) {
        align();
        put(1, 24);
        put(code, 8);
    }
    template <std::size_t N> void code(const std::array<tb::code, N> &t, int a, int b = 0) {
        for (auto &c : t)
            if (c.a == a && c.b == b)
                return bits(c.bits);
        ok = false;
    }

    void sequence() {
        start(0xB3);
        put(unsigned(width), 12), put(unsigned(height), 12), put(1, 4), put(4, 4), put(5000, 18), bit(1), put(112, 10);
        bit(0), bit(0), bit(0); // constrained, default intra and non-intra matrices
        start(0xB5);
        put(1, 4), put(0x48, 8), bit(1), put(1, 2), put(0, 2), put(0, 2), put(0, 12), bit(1), put(0, 8), bit(0), put(0, 2),
            put(0, 5);
        start(0xB8);
        put(0, 25), bit(1), bit(0); // time code, closed GOP, not broken
    }
    void picture(char t, unsigned temporal, frame *forward, frame *backward) {
        type = t;
        fwd = forward;
        bwd = backward;
        cur = blank(width, height);
        start(0x00);
        put(temporal, 10), put(t == 'I' ? 1 : t == 'P' ? 2 : 3, 3), put(0xFFFF, 16);
        if (t != 'I')
            bit(0), put(7, 3);
        if (t == 'B')
            bit(0), put(7, 3);
        bit(0);
        start(0xB5);
        put(8, 4);
        unsigned f0 = t == 'I' ? 15 : 1, f1 = t == 'B' ? 1 : 15;
        put(f0, 4), put(f0, 4), put(f1, 4), put(f1, 4);
        put(0, 2), put(3, 2);                // 8-bit DC, frame picture
        bit(0), bit(1), bit(0), bit(0);      // top_field_first, frame_pred_frame_dct, concealment, linear q
        bit(0), bit(0), bit(0), bit(1);      // intra_vlc_format, alternate_scan, repeat, chroma_420_type
        bit(1), bit(0);                      // progressive_frame, composite_display
    }
    void slice(unsigned row) {
        start(u8(row + 1));
        put(unsigned(qcode), 5), bit(0);
        dc[0] = dc[1] = dc[2] = 128;
        pmv[0][0] = pmv[0][1] = pmv[1][0] = pmv[1][1] = 0;
        address = int(row) * mbw - 1;
        pending_skip = 0;
    }
    void increment() {
        unsigned n = unsigned(pending_skip) + 1;
        while (n > 33) {
            bits("0000 0001 000");
            n -= 33;
        }
        code(tb::address_codes, int(n));
        address += pending_skip + 1;
        pending_skip = 0;
    }
    int qs() const { return 2 * qcode; }

    std::pair<plane *, std::pair<int, int>> where(int i) {
        int mx = address % mbw, my = address / mbw;
        if (i < 4)
            return {&cur.c[0], {16 * mx + 8 * (i & 1), 16 * my + 8 * (i >> 1)}};
        return {&cur.c[i - 3], {8 * mx, 8 * my}};
    }
    void ac(const coeffs &list, bool non_intra_first) {
        bool first = non_intra_first;
        for (auto [run, level] : list) {
            int m = std::abs(level);
            bool found = false;
            if (first && run == 0 && m == 1) {
                bit(1);
                found = true;
            } else
                for (auto &c : tb::dct_zero_codes)
                    if (c.a == run && c.b == m && c.a < tb::end_of_block) {
                        bits(c.bits);
                        found = true;
                        break;
                    }
            if (found)
                bit(level < 0);
            else {
                bits("0000 01");
                put(unsigned(run), 6);
                put(unsigned(level) & 0xFFF, 12);
            }
            first = false;
        }
        bits("10");
    }
    void dequant(i16 *b, const coeffs &list, bool intra, int start) {
        int n = start, sum = b[0];
        for (auto [run, level] : list) {
            n += run + 1;
            unsigned j = tb::zigzag[unsigned(n)];
            int w = intra ? tb::default_intra[j] : 16;
            int v = intra ? std::abs(level) * qs() * w / 16 : (2 * std::abs(level) + 1) * qs() * w / 32;
            v = std::min(v, level < 0 ? 2048 : 2047);
            b[j] = i16(level < 0 ? -v : v);
            sum += b[j];
        }
        if (!(sum & 1))
            b[63] ^= 1;
    }
    coeffs random_coeffs(bool need_one) {
        coeffs list;
        int used = need_one ? -1 : 0, count = rand(need_one ? 1 : 0, 6);
        for (int i = 0; i < count; ++i) {
            int run = rand(0, 12), level = rand(1, 12);
            if (rand(0, 7) == 0)
                level = rand(40, 1500); // escapes and saturation
            if (used + run + 1 > 63)
                break;
            used += run + 1;
            list.push_back({run, rand(0, 1) ? -level : level});
        }
        return list;
    }

    void intra(bool quant, int new_q = 0) {
        increment();
        if (type == 'I')
            bits(quant ? "01" : "1");
        else
            bits(quant ? "0000 01" : "0001 1");
        if (quant)
            qcode = new_q, put(unsigned(new_q), 5);
        for (int i = 0; i < 6; ++i) {
            unsigned cc = i < 4 ? 0 : unsigned(i - 3);
            int target = rand(30, 225), diff = target - dc[cc], size = int(std::bit_width(unsigned(std::abs(diff))));
            if (cc)
                code(tb::dc_chroma_codes, size);
            else
                code(tb::dc_luma_codes, size);
            if (size)
                put(unsigned(diff > 0 ? diff : diff + (1 << size) - 1), unsigned(size));
            dc[cc] = target;
            coeffs list = random_coeffs(false);
            ac(list, false);
            alignas(64) i16 b[64]{};
            b[0] = i16(target * 8);
            dequant(b, list, true, 0);
            auto [p, xy] = where(i);
            k::ref_idct_put(b, p->p.data() + xy.second * p->w + xy.first, p->w);
        }
        pmv[0][0] = pmv[0][1] = pmv[1][0] = pmv[1][1] = 0;
        last_flags = tb::intra;
    }
    void motion(int s, int x, int y) {
        for (int t = 0; t < 2; ++t) {
            int delta = (t ? y : x) - pmv[s][t];
            code(tb::motion_codes, std::abs(delta));
            if (delta)
                bit(delta < 0);
            pmv[s][t] = t ? y : x;
        }
    }
    static int half(const plane &r, int x, int y, int hx, int hy) {
        if (hx && hy)
            return (r.at(x, y) + r.at(x + 1, y) + r.at(x, y + 1) + r.at(x + 1, y + 1) + 2) >> 2;
        if (hx)
            return (r.at(x, y) + r.at(x + 1, y) + 1) >> 1;
        if (hy)
            return (r.at(x, y) + r.at(x, y + 1) + 1) >> 1;
        return r.at(x, y);
    }
    void predict(int flags, const int (&v)[2][2]) {
        int mx = address % mbw, my = address / mbw;
        for (int c = 0; c < 3; ++c) {
            int n = c ? 8 : 16;
            for (int y = 0; y < n; ++y)
                for (int x = 0; x < n; ++x) {
                    int p[2]{}, got = 0;
                    for (int s = 0; s < 2; ++s) {
                        if (!(flags & (s ? tb::backward : tb::forward)))
                            continue;
                        int vx = c ? v[s][0] / 2 : v[s][0], vy = c ? v[s][1] / 2 : v[s][1];
                        const plane &r = (s ? bwd : fwd)->c[c];
                        p[got++] = half(r, n * mx + x + (vx >> 1), n * my + y + (vy >> 1), vx & 1, vy & 1);
                    }
                    cur.c[c].p[std::size_t((n * my + y) * cur.c[c].w + n * mx + x)] =
                        u8(got == 2 ? (p[0] + p[1] + 1) >> 1 : p[0]);
                }
        }
    }
    void inter(int flags, std::array<int, 2> f = {}, std::array<int, 2> b = {}, int new_q = 0) {
        increment();
        if (type == 'P')
            code(tb::p_type_codes, flags);
        else
            code(tb::b_type_codes, flags);
        if (flags & tb::quant)
            qcode = new_q, put(unsigned(new_q), 5);
        if (flags & tb::forward)
            motion(0, f[0], f[1]);
        if (flags & tb::backward)
            motion(1, b[0], b[1]);
        int v[2][2] = {{f[0], f[1]}, {b[0], b[1]}};
        if (type == 'P' && !(flags & tb::forward)) {
            pmv[0][0] = pmv[0][1] = pmv[1][0] = pmv[1][1] = 0;
            v[0][0] = v[0][1] = 0;
            predict(tb::forward, v);
        } else
            predict(flags, v);
        dc[0] = dc[1] = dc[2] = 128;
        last_flags = flags;
        if (flags & tb::pattern) {
            int cbp = rand(1, 63);
            code(tb::pattern_codes, cbp);
            for (int i = 0; i < 6; ++i) {
                if (!(cbp & (32 >> i)))
                    continue;
                coeffs list = random_coeffs(true);
                ac(list, true);
                alignas(64) i16 blk[64]{};
                dequant(blk, list, false, -1);
                auto [p, xy] = where(i);
                k::ref_idct_add(blk, p->p.data() + xy.second * p->w + xy.first, p->w);
            }
        }
    }
    void skip(int n) {
        for (int i = 0; i < n; ++i) {
            ++address;
            int v[2][2] = {{pmv[0][0], pmv[0][1]}, {pmv[1][0], pmv[1][1]}};
            if (type == 'P') {
                pmv[0][0] = pmv[0][1] = pmv[1][0] = pmv[1][1] = 0;
                v[0][0] = v[0][1] = 0;
                predict(tb::forward, v);
            } else
                predict(last_flags & (tb::forward | tb::backward), v);
        }
        address -= n;
        pending_skip += n; // increment() advances the address past them
    }
    std::vector<std::byte> finish() {
        start(0xB7);
        return out;
    }
};

struct sample_stream {
    std::vector<std::byte> bytes;
    frame i, p, b;
    bool ok;
};
sample_stream make_stream() {
    encoder e(48, 32);
    e.sequence();
    e.picture('I', 0, nullptr, nullptr);
    e.slice(0);
    e.intra(false), e.intra(true, 3), e.intra(false);
    e.slice(1);
    e.intra(false), e.intra(false), e.intra(true, 12);
    frame i = e.cur;
    e.picture('P', 2, &i, nullptr);
    e.slice(0);
    e.inter(tb::forward | tb::pattern, {3, -1});
    e.skip(1);
    e.inter(tb::forward, {-2, 5});
    e.slice(1);
    e.inter(tb::pattern);
    e.intra(false);
    e.inter(tb::quant | tb::forward | tb::pattern, {7, 2}, {}, 5);
    frame p = e.cur;
    e.picture('B', 1, &i, &p);
    e.slice(0);
    e.inter(tb::forward | tb::backward, {1, 0}, {0, -2});
    e.skip(1);
    e.inter(tb::backward | tb::pattern, {}, {4, 3});
    e.slice(1);
    e.inter(tb::forward | tb::pattern, {-3, -3});
    e.intra(false);
    e.inter(tb::forward, {2, 6});
    frame b = e.cur;
    return {e.finish(), i, p, b, e.ok};
}
bool same(const mpeg2::picture &pic, const frame &f) {
    const u8 *src[3] = {pic.y, pic.u, pic.v};
    for (int c = 0; c < 3; ++c) {
        std::ptrdiff_t stride = c ? pic.c_stride : pic.y_stride;
        for (int y = 0; y < f.c[c].h; ++y)
            if (std::memcmp(src[c] + y * stride, f.c[c].p.data() + y * f.c[c].w, std::size_t(f.c[c].w)))
                return false;
    }
    return true;
}
int drain(mpeg2::decoder &d, std::span<const std::byte> s) {
    d.feed(s);
    for (int n = 0; n < 16; ++n) {
        auto p = d.next();
        if (!p)
            return -1;
        if (!*p)
            return n;
    }
    return -2;
}

[[=madi::Suite{"mpeg2", "decodes I, P and B pictures exactly as the spec model"}]] void model() {
    auto s = make_stream();
    madi::REQUIRE!(s.ok);
    auto d = mpeg2::decoder::open(48, 32);
    madi::REQUIRE!(d);
    d->feed(s.bytes);
    const frame *order[] = {&s.i, &s.b, &s.p};
    const mpeg2::picture_type types[] = {mpeg2::picture_type::intra, mpeg2::picture_type::bidirectional,
                                         mpeg2::picture_type::predicted};
    for (int n = 0; n < 3; ++n) {
        auto p = d->next();
        madi::REQUIRE!(p && *p);
        madi::EXPECT!((*p)->type == types[n] && (*p)->temporal_reference == unsigned(n) && (*p)->width == 48);
        madi::EXPECT!(same(**p, *order[n]));
    }
    auto end = d->next();
    madi::EXPECT!(end && !*end);
}

[[=madi::Suite{"mpeg2", "decoding a picture allocates nothing"}]] void allocation() {
    auto s = make_stream();
    auto d = mpeg2::decoder::open(48, 32);
    madi::REQUIRE!(d);
    d->feed(s.bytes);
    int n = 0;
    auto c = madi::bench::count([&] {
        for (;;) {
            auto p = d->next();
            if (!p || !*p)
                break;
            ++n;
        }
    });
    madi::EXPECT!(c && c->allocations == 0 && n == 3);
}

[[=madi::Suite{"mpeg2", "rejects bad sizes, missing references and malformed headers"}]] void rejects() {
    madi::EXPECT!(!mpeg2::decoder::open(0, 16) && !mpeg2::decoder::open(17, 16) && !mpeg2::decoder::open(4096, 16));
    auto s = make_stream();
    auto small = mpeg2::decoder::open(32, 32);
    madi::REQUIRE!(small);
    madi::EXPECT!(drain(*small, s.bytes) == -1); // sequence size differs from the decoder's
    // A P picture first has no reference.
    encoder e(32, 32);
    e.sequence();
    e.picture('P', 0, nullptr, nullptr);
    e.cur = blank(32, 32);
    frame none = blank(32, 32);
    e.fwd = &none;
    e.slice(0);
    e.inter(tb::forward, {0, 0});
    e.inter(tb::forward, {0, 0});
    auto p_first = e.finish();
    madi::EXPECT!(drain(*small, p_first) == -1);
    std::vector<std::byte> stray{std::byte{0}, std::byte{0}, std::byte{1}, std::byte{1}, std::byte{0xFF}};
    madi::EXPECT!(drain(*small, stray) == -1);
}

[[=madi::Suite{"mpeg2", "every truncation and bit flip fails cleanly"}]] void corruption() {
    auto s = make_stream();
    auto d = mpeg2::decoder::open(48, 32);
    madi::REQUIRE!(d);
    int failed = 0;
    for (std::size_t n = 0; n < s.bytes.size(); ++n)
        failed += drain(*d, std::span(s.bytes).first(n)) < 3;
    madi::EXPECT!(failed > int(s.bytes.size() / 2)); // most prefixes lose a picture or fail
    std::vector<std::byte> flipped = s.bytes;
    int outcomes[2]{};
    for (std::size_t i = 0; i < flipped.size(); ++i)
        for (int b = 0; b < 8; ++b) {
            flipped[i] ^= std::byte(1 << b);
            ++outcomes[drain(*d, flipped) == 3];
            flipped[i] ^= std::byte(1 << b);
        }
    madi::EXPECT!(outcomes[0] > 0 && drain(*d, s.bytes) == 3);
}


[[=madi::Suite{"mpeg2", "AVX-512 IDCT matches the scalar reference"}]] void idct() {
    std::minstd_rand rng(7);
    auto r = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
    alignas(64) i16 b[64];
    alignas(64) u8 got[16 * 8], want[16 * 8];
    int bad = 0;
    for (int t = 0; t < 20000; ++t) {
        std::fill_n(b, 64, i16(0));
        const bool extreme = t % 10 == 0;
        for (int n = r(1, extreme ? 64 : 6); n--;)
            b[r(0, 63)] = i16(extreme ? r(-32768, 32767) : r(-2048, 2047));
        unsigned rows = 0;
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x)
                rows |= unsigned(b[8 * y + x] != 0) << y;
        for (int add = 0; add < 2; ++add) {
            for (int i = 0; i < 16 * 8; ++i)
                got[i] = want[i] = u8(r(0, 255));
            if (add) {
                k::idct_add(b, got, 16, t & 1 ? rows : 0xFF);
                k::ref_idct_add(b, want, 16);
            } else {
                k::idct_put(b, got, 16, t & 1 ? rows : 0xFF);
                k::ref_idct_put(b, want, 16);
            }
            bad += std::memcmp(got, want, sizeof got) != 0;
        }
        std::fill_n(b, 64, i16(0));
        b[0] = i16(r(-2048, 2047));
        for (int i = 0; i < 16 * 8; ++i)
            got[i] = want[i] = u8(r(0, 255));
        k::dc_add(b[0], got, 16);
        k::ref_idct_add(b, want, 16);
        bad += std::memcmp(got, want, sizeof got) != 0;
    }
    madi::EXPECT!(bad == 0);
}

[[=madi::Suite{"mpeg2", "IDCT meets IEEE 1180 accuracy"}]] void ieee1180() {
    double cosine[8][8];
    for (int i = 0; i < 8; ++i)
        for (int j = 0; j < 8; ++j)
            cosine[i][j] = (i ? 0.5 : std::sqrt(0.125)) * std::cos((2 * j + 1) * i * std::numbers::pi / 16);
    bool pass = true;
    for (auto [lo, hi] : {std::pair{256, 255}, {5, 5}, {300, 300}})
        for (int sign : {1, -1}) {
            std::uint32_t randx = 1;
            auto rnd = [&] {
                randx = randx * 1103515245u + 12345u;
                double x = double(randx & 0x7FFFFFFEu) / double(0x7FFFFFFF) * (lo + hi + 1);
                return int(x) - lo;
            };
            double err[64]{}, sq[64]{};
            int peak = 0;
            for (int t = 0; t < 10000; ++t) {
                double f[64], g[64];
                for (int i = 0; i < 64; ++i)
                    f[i] = sign * rnd();
                alignas(64) i16 coef[64];
                double tmp[64];
                for (int u = 0; u < 8; ++u) // forward, separable
                    for (int x = 0; x < 8; ++x) {
                        double s = 0;
                        for (int y = 0; y < 8; ++y)
                            s += cosine[u][y] * f[8 * y + x];
                        tmp[8 * u + x] = s;
                    }
                for (int u = 0; u < 8; ++u)
                    for (int v = 0; v < 8; ++v) {
                        double s = 0;
                        for (int x = 0; x < 8; ++x)
                            s += cosine[v][x] * tmp[8 * u + x];
                        coef[8 * u + v] = i16(std::clamp(int(std::floor(s + 0.5)), -2048, 2047));
                    }
                for (int y = 0; y < 8; ++y) // exact inverse
                    for (int v = 0; v < 8; ++v) {
                        double s = 0;
                        for (int u = 0; u < 8; ++u)
                            s += cosine[u][y] * coef[8 * u + v];
                        tmp[8 * y + v] = s;
                    }
                for (int y = 0; y < 8; ++y)
                    for (int x = 0; x < 8; ++x) {
                        double s = 0;
                        for (int v = 0; v < 8; ++v)
                            s += cosine[v][x] * tmp[8 * y + v];
                        g[8 * y + x] = std::clamp(std::floor(s + 0.5), -256.0, 255.0);
                    }
                alignas(64) i16 rows[64];
                k::detail::ref_rows(coef, rows);
                for (int y = 0; y < 8; ++y)
                    for (int x = 0; x < 8; ++x) {
                        int e = std::clamp(k::detail::ref_column(rows, y, x), -256, 255) - int(g[8 * y + x]);
                        peak = std::max(peak, std::abs(e));
                        err[8 * y + x] += e;
                        sq[8 * y + x] += e * e;
                    }
            }
            double total_err = 0, total_sq = 0;
            for (int i = 0; i < 64; ++i) {
                pass &= std::abs(err[i]) / 10000 <= 0.015 && sq[i] / 10000 <= 0.06;
                total_err += err[i];
                total_sq += sq[i];
            }
            pass &= peak <= 1 && std::abs(total_err) / 640000 <= 0.0015 && total_sq / 640000 <= 0.02;
        }
    madi::EXPECT!(pass);
}

[[=madi::Suite{"mpeg2", "AVX-512 prediction matches the scalar reference"}]] void prediction() {
    std::minstd_rand rng(11);
    auto r = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(rng); };
    constexpr int stride = 256;
    std::vector<u8> src(stride * 40), got(stride * 40), want(stride * 40);
    for (auto &v : src)
        v = u8(r(0, 255));
    int bad = 0;
    for (int t = 0; t < 4000; ++t) {
        const bool wide = t % 3 == 0;
        const int w = wide ? 8 * r(1, 24) : (r(0, 1) ? 16 : 8), h = wide ? r(1, 16) : 2 * r(1, 8);
        const int hx = r(0, 1), hy = r(0, 1);
        const bool average = r(0, 1);
        const int ds = t & 1 ? stride : 2 * stride; // destination stride
        for (std::size_t i = 0; i < got.size(); ++i)
            got[i] = want[i] = u8(r(0, 255));
        const u8 *s = src.data() + r(0, 7);
        if (wide)
            k::predict_wide(got.data(), ds, s, stride, w, h, hx, hy, average);
        else
            k::predict(got.data(), ds, s, stride, w, h, hx, hy, average);
        k::ref_predict(want.data(), ds, s, stride, w, h, hx, hy, average);
        bad += got != want;
    }
    madi::EXPECT!(bad == 0);
}

[[=madi::Suite{"mpeg2", "AVX-512 colour conversion matches the scalar reference"}]] void colour() {
    std::minstd_rand rng(13);
    constexpr unsigned w = 64, h = 16;
    std::vector<u8> y(w * h), u(w * h / 4), v(w * h / 4), got(w * h * 4), want(w * h * 4);
    for (auto *p : {&y, &u, &v})
        for (auto &x : *p)
            x = u8(rng());
    bool ok = true;
    for (bool interlaced : {false, true}) {
        k::planes p{y.data(), u.data(), v.data(), w, w / 2, w, h, interlaced};
        k::to_rgba(p, got.data());
        k::ref_to_rgba(p, want.data());
        ok &= got == want;
    }
    madi::EXPECT!(ok);
    mpeg2::picture pic{y.data(), u.data(), v.data(), w, w / 2, w, h, 0, mpeg2::picture_type::intra, true};
    std::vector<std::byte> small(w * h * 4 - 1);
    madi::EXPECT!(!mpeg2::to_rgba(pic, small));
}

[[=madi::Suite{"mpeg2", "AVX-512 start-code search matches the scalar reference"}]] void start_codes() {
    std::minstd_rand rng(17);
    std::vector<u8> buf(700);
    int bad = 0;
    for (int t = 0; t < 300; ++t) {
        for (auto &b : buf) {
            unsigned x = rng() % 8;
            b = u8(x < 5 ? 0 : x == 5 ? 1 : rng());
        }
        for (auto &b : buf)
            if (b == 1 && rng() % 4)
                b = 2;
        for (std::size_t from = 0; from < buf.size(); from += 1 + rng() % 40) {
            std::size_t size = buf.size() - rng() % 70;
            bad += k::find_start(buf.data(), size, from) != k::ref_find_start(buf.data(), size, from);
        }
    }
    madi::EXPECT!(bad == 0);
}

[[=madi::Suite{"mpeg2", "lookup tables decode every Annex B code"}]] void tables() {
    std::minstd_rand rng(19);
    auto value = [](const char *s, unsigned &len) {
        std::uint64_t v = 0;
        len = 0;
        for (; *s; ++s)
            if (*s != ' ')
                v = v << 1 | unsigned(*s - '0'), ++len;
        return v;
    };
    int bad = 0;
    auto flat = [&](const auto &t, const auto &codes) {
        const unsigned bits = t.bits;
        for (auto &c : codes) {
            unsigned len;
            std::uint64_t w = value(c.bits, len) << (64 - len) | (std::uint64_t(rng()) >> (len % 31));
            auto e = t.entries[w >> (64 - bits)];
            bad += e.length != len || e.a != c.a || e.b != c.b;
        }
    };
    auto grouped = [&](const auto &t, const auto &codes) {
        for (auto &c : codes) {
            unsigned len;
            std::uint64_t w = value(c.bits, len) << (64 - len) | (std::uint64_t(rng()) >> (len % 31));
            unsigned z = unsigned(std::countl_zero(w));
            auto e = t.entries[t.offset[z] + unsigned((w << (z + 1)) >> (64 - t.rest[z]))];
            bad += e.length != len || e.a != c.a || e.b != c.b;
        }
    };
    flat(tb::address, tb::address_codes), flat(tb::i_type, tb::i_type_codes), flat(tb::p_type, tb::p_type_codes);
    flat(tb::b_type, tb::b_type_codes), flat(tb::coded_pattern, tb::pattern_codes), flat(tb::motion, tb::motion_codes);
    flat(tb::dc_luma, tb::dc_luma_codes), flat(tb::dc_chroma, tb::dc_chroma_codes);
    grouped(tb::dct_zero, tb::dct_zero_codes), grouped(tb::dct_one, tb::dct_one_codes);
    madi::EXPECT!(bad == 0);
}

std::vector<std::byte> pss_fixture(std::span<const std::byte> video, std::span<const std::int16_t> pcm, unsigned interleave) {
    std::vector<std::byte> out;
    auto push = [&](std::initializer_list<unsigned> v) { for (auto x : v) out.push_back(std::byte(x)); };
    auto le = [&](unsigned v) { push({v & 255, v >> 8 & 255, v >> 16 & 255, v >> 24}); };
    auto pes = [&](unsigned id, std::span<const std::byte> body, unsigned sub) {
        const unsigned n = 3 + sub + unsigned(body.size());
        push({0, 0, 1, id, n >> 8, n & 255, 0x81, 0, 0});
        for (unsigned i = 0; i < sub; ++i) push({0xA0});
        out.insert(out.end(), body.begin(), body.end());
    };
    push({0, 0, 1, 0xBA, 0x44, 0, 4, 0, 4, 1, 1, 0x89, 0xC3, 0xF8});
    pes(0xE0, video, 0);
    std::vector<std::byte> sound;
    auto put = [&](unsigned v) { for (int i = 0; i < 4; ++i) sound.push_back(std::byte(v >> 8 * i)); };
    sound.insert(sound.end(), {std::byte{'S'}, std::byte{'S'}, std::byte{'h'}, std::byte{'d'}});
    put(24), put(1), put(48000), put(2), put(interleave), put(0), put(0);
    sound.insert(sound.end(), {std::byte{'S'}, std::byte{'S'}, std::byte{'b'}, std::byte{'d'}});
    put(unsigned(pcm.size() * 2));
    for (auto v : pcm) sound.push_back(std::byte(v & 255)), sound.push_back(std::byte(unsigned(v) >> 8 & 255));
    pes(0xBD, sound, 4);
    push({0, 0, 1, 0xB9});
    return out;
}
[[=madi::Suite{"mpeg2", "PSS demux separates video and SShd PCM and interleaves channels"}]] void pss() {
    const std::array<std::byte, 5> video{std::byte{0}, std::byte{0}, std::byte{1}, std::byte{0xB3}, std::byte{7}};
    const std::array<std::int16_t, 8> body{1, 2, 3, 4, 5, 6, 7, 8};
    auto stream = pss_fixture(video, body, 4);
    auto d = mpeg2::demux(stream);
    madi::REQUIRE!(d && std::ranges::equal(d->video, video));
    auto h = mpeg2::parse_sshd(d->audio);
    madi::REQUIRE!(h && h->rate == 48000 && h->channels == 2 && h->interleave == 4);
    std::vector<std::int16_t> pcm;
    mpeg2::interleave_pcm(*h, pcm);
    madi::EXPECT!(pcm == std::vector<std::int16_t>{1, 3, 2, 4, 5, 7, 6, 8});
    for (std::size_t n = 0; n < stream.size(); ++n)
        madi::EXPECT!(!mpeg2::demux(std::span(stream).first(n)));
    auto odd = d->audio;
    odd[36] = std::byte{2};
    madi::EXPECT!(!mpeg2::parse_sshd(odd));
}
}
