export module norma_fixtures;
import std;
export namespace fixtures {
using data = std::vector<std::byte>;
inline void put(data &b, unsigned pos, unsigned v, unsigned n = 4, bool big = false) {
    for (unsigned i = 0; i < n; ++i)
        b[pos + (big ? n - 1 - i : i)] = std::byte(v >> (8 * i));
}
inline void text(data &b, unsigned pos, std::string_view s) { std::memcpy(b.data() + pos, s.data(), s.size()); }
inline data iso() {
    data b(24 * 2048);
    auto dual = [&](unsigned p, unsigned v, unsigned n = 4) {
        put(b, p, v, n);
        put(b, p + n, v, n, true);
    };
    auto rec = [&](unsigned p, std::string_view name, unsigned block, unsigned len, unsigned flags) {
        unsigned n = unsigned(33 + name.size() + (name.size() % 2 == 0));
        b[p] = std::byte(n);
        dual(p + 2, block);
        dual(p + 10, len);
        b[p + 25] = std::byte(flags);
        dual(p + 28, 1, 2);
        b[p + 32] = std::byte(name.size());
        text(b, p + 33, name);
        return p + n;
    };
    unsigned p = 16 * 2048;
    text(b, p, "\1CD001\1");
    text(b, p + 2048, "\377CD001\1");
    dual(p + 80, 24);
    dual(p + 120, 1, 2);
    dual(p + 124, 1, 2);
    dual(p + 128, 2048, 2);
    std::string_view dot("\0", 1);
    rec(p + 156, dot, 18, 2048, 2);
    p = rec(18 * 2048, dot, 18, 2048, 2);
    p = rec(p, "\1", 18, 2048, 2);
    p = rec(p, "SUB", 19, 4096, 2);
    p = rec(p, "B.;1", 21, 0, 0);
    rec(p, "B.;2", 21, 0, 0);
    p = rec(19 * 2048, dot, 19, 4096, 2);
    rec(p, "\1", 18, 2048, 2);
    p = rec(20 * 2048, "A.BIN;1", 21, 2048, 128);
    rec(p, "A.BIN;1", 23, 2, 0);
    text(b, 22 * 2048 - 1, "e");
    text(b, 23 * 2048, "nd");
    return b;
}
inline data elf() {
    data b(86);
    text(b, 0, "\177ELF\1\1\1");
    put(b, 16, 2, 2);
    put(b, 18, 8, 2);
    put(b, 20, 1);
    put(b, 24, 4096);
    put(b, 28, 52);
    put(b, 40, 52, 2);
    put(b, 42, 32, 2);
    put(b, 44, 1, 2);
    put(b, 52, 1);
    put(b, 56, 84);
    put(b, 60, 4096);
    put(b, 68, 2);
    put(b, 72, 4);
    return b;
}
inline data tim2(unsigned align) {
    unsigned next = align == 16 ? 80 : 256;
    data b(next + 114);
    text(b, 0, "TIM2");
    b[4] = std::byte{4};
    b[5] = std::byte(align == 128);
    b[6] = std::byte{2};
    for (unsigned p : {align, next}) {
        bool indexed = p == next;
        put(b, p, indexed ? 114 : 64);
        put(b, p + 4, indexed ? 64 : 0);
        put(b, p + 8, indexed ? 2 : 16);
        put(b, p + 12, 48, 2);
        put(b, p + 14, indexed ? 16 : 0, 2);
        b[p + 17] = std::byte{1};
        b[p + 18] = std::byte(indexed ? 3 : 0);
        b[p + 19] = std::byte(indexed ? 4 : 3);
        put(b, p + 20, 2, 2);
        put(b, p + 22, 2, 2);
    }
    return b;
}
inline data vag() {
    data b(80);
    text(b, 0, "VAGp");
    put(b, 4, 0x20, 4, true);
    put(b, 12, 32, 4, true);
    put(b, 16, 44100, 4, true);
    text(b, 32, "0123456789ABCDEF");
    b[49] = std::byte{6};
    b[65] = std::byte{3};
    return b;
}
}
export namespace fixtures {
inline data raw(const data &cooked, unsigned mode) {
    data b(cooked.size() / 2048 * 2352);
    for (unsigned i = 0; i < cooked.size() / 2048; ++i) {
        auto p = b.data() + 2352 * i;
        std::memset(p + 1, 255, 10);
        p[15] = std::byte(mode);
        std::memcpy(p + (mode == 1 ? 16 : 24), cooked.data() + 2048 * i, 2048);
    }
    return b;
}
}

export namespace fixtures {
inline data tables() {
    auto b = iso();
    auto p = 16 * 2048;
    put(b, p + 132, 22);
    put(b, p + 136, 22, 4, true);
    for (unsigned i = 0; i < 4; ++i) {
        unsigned pos = 2048 * (10 + i);
        put(b, p + 140 + i * 4, 10 + i, 4, i >= 2);
        b[pos] = std::byte{1};
        put(b, pos + 2, 18, 4, i >= 2);
        put(b, pos + 6, 1, 2, i >= 2);
        b[pos + 10] = std::byte{3};
        put(b, pos + 12, 19, 4, i >= 2);
        put(b, pos + 16, 1, 2, i >= 2);
        text(b, pos + 18, "SUB");
    }
    return b;
}
}

export namespace fixtures {
inline data workload(unsigned count, unsigned payload_sectors = 512) {
    unsigned directory_sectors = (count + 39) / 40 + 1;
    unsigned leaf = 18 + directory_sectors, base = leaf + 7, blocks = base + payload_sectors;
    auto b = iso();
    b.resize(18 * 2048);
    b.resize(blocks * 2048);
    auto dual = [&](unsigned p, unsigned v, unsigned n = 4) {
        put(b, p, v, n);
        put(b, p + n, v, n, true);
    };
    unsigned root_bytes = directory_sectors * 2048;
    dual(16 * 2048 + 80, blocks);
    dual(16 * 2048 + 166, root_bytes);
    auto rec = [&](unsigned &pos, std::string_view name, unsigned block, unsigned length, unsigned flags) {
        auto n = unsigned(33 + name.size() + (name.size() % 2 == 0));
        if (pos % 2048 + n > 2048)
            pos = (pos / 2048 + 1) * 2048;
        b[pos] = std::byte(n);
        dual(pos + 2, block);
        dual(pos + 10, length);
        b[pos + 25] = std::byte(flags);
        dual(pos + 28, 1, 2);
        b[pos + 32] = std::byte(name.size());
        text(b, pos + 33, name);
        pos += n;
    };
    unsigned p = 18 * 2048;
    std::string_view dot("\0", 1);
    rec(p, dot, 18, root_bytes, 2);
    rec(p, "\1", 18, root_bytes, 2);
    rec(p, "D", leaf, 2048, 2);
    rec(p, "VERS;1", base, 1, 0);
    rec(p, "VERS;2", base, 1, 0);
    for (unsigned i = 0; i < count - 11; ++i)
        rec(p, std::format("A{:06}.BIN;1", i), base + i % payload_sectors, 2048, 0);
    for (unsigned i = 0; i < 7; ++i) {
        p = (leaf + i) * 2048;
        rec(p, dot, leaf + i, 2048, 2);
        rec(p, "\1", i ? leaf + i - 1 : 18, i ? 2048 : root_bytes, 2);
        if (i < 6)
            rec(p, "D", leaf + i + 1, 2048, 2);
        else {
            rec(p, "SPLIT;1", base, 2048, 128);
            rec(p, "SPLIT;1", blocks - 1, 2048, 0);
        }
    }
    for (unsigned i = 0; i < payload_sectors; ++i)
        std::memset(b.data() + (base + i) * 2048, int(i % 251), 2048);
    return b;
}
}
