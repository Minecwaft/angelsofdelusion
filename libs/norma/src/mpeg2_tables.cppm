export module norma.mpeg2:tables;
import std;

// ISO/IEC 13818-2 Annex B variable-length codes, written as in the standard's tables and turned into lookup tables at compile time.
export namespace norma::mpeg2::tables {
struct code {
    const char *bits;
    std::uint8_t a, b; // symbol: (run, level), (value, 0) or flags
};
// A decoded entry: symbol and code length (0 = no valid code).
struct [[gnu::explicit_padding, gnu::size_le(4)]] alignas(4) entry {
    std::uint8_t a, b, length, sign{};
};

// Lookup by leading zeros: a code with z leading zeros and a 1 continues with up to rest[z] more
// bits; group z holds 2^rest[z] entries indexed by those bits. Every group has rest >= 1 so the
// index shift is always defined. The arrays are static storage emitted at compile time.
struct vlc {
    std::span<const std::uint16_t> offset;
    std::span<const std::uint8_t> rest;
    std::span<const entry> entries;
};

consteval unsigned length_of(const char *s) {
    unsigned n = 0;
    for (; *s; ++s)
        if (*s == '0' || *s == '1')
            ++n;
        else if (*s != ' ')
            throw "VLC code contains a character other than 0, 1 or space";
    if (!n || n > 24)
        throw "VLC code is empty or longer than 24 bits";
    return n;
}
consteval std::uint32_t value_of(const char *s) {
    std::uint32_t v = 0;
    for (; *s; ++s)
        if (*s != ' ')
            v = v << 1 | unsigned(*s == '1');
    return v;
}
// Leading zeros, or the whole length for an all-zero code (valid only in a direct table).
consteval unsigned zeros_of(const char *s) {
    unsigned z = 0;
    for (; *s && *s != '1'; ++s)
        if (*s == '0')
            ++z;
    return z;
}
// One parsed code: its length, leading zeros and value.
struct parsed_code {
    std::uint32_t value;
    unsigned length, zeros;
    std::uint8_t a, b;
};
consteval std::vector<parsed_code> parse_codes(std::span<const code> codes) {
    std::vector<parsed_code> out;
    for (auto &c : codes)
        out.push_back({value_of(c.bits), length_of(c.bits), zeros_of(c.bits), c.a, c.b});
    return out;
}
// Every index whose first `len` of `width` bits equal `value` decodes to the code.
consteval void place(std::vector<entry> &entries, std::size_t base, unsigned width, std::uint32_t value,
                     unsigned len, entry e) {
    std::uint32_t first = value << (width - len), count = 1u << (width - len);
    for (std::uint32_t i = first; i < first + count; ++i) {
        if (entries[base + i].length)
            throw "VLC table is not prefix-free";
        entries[base + i] = e;
    }
}

// The codes are parsed once into growable arrays during constant evaluation; the P4147 bridge
// then emits them as static arrays, so no table size is computed separately.
struct vlc_draft {
    std::vector<std::uint16_t> offset;
    std::vector<std::uint8_t> rest;
    std::vector<entry> entries;
    consteval vlc constexpr_runtime() && {
        return {std::define_static_array(offset), std::define_static_array(rest), std::define_static_array(entries)};
    }
};
consteval vlc_draft vlc_of(std::span<const code> source) {
    const auto codes = parse_codes(source);
    vlc_draft v;
    for (auto &c : codes) {
        if (c.zeros == c.length)
            throw "VLC code without a 1 bit";
        if (c.zeros >= v.rest.size())
            v.rest.resize(c.zeros + 1, 1);
        v.rest[c.zeros] = std::uint8_t(std::max<unsigned>(v.rest[c.zeros], c.length - c.zeros - 1));
    }
    std::size_t at = 0;
    for (auto r : v.rest) {
        v.offset.push_back(std::uint16_t(at));
        at += std::size_t(1) << r;
    }
    if (at > 65536)
        throw "VLC table too large for 16-bit offsets";
    v.entries.resize(at);
    for (auto &c : codes) {
        unsigned tail = c.length - c.zeros - 1;
        place(v.entries, v.offset[c.zeros], v.rest[c.zeros], c.value & ((1u << tail) - 1), tail,
              {c.a, c.b, std::uint8_t(c.length)});
    }
    return v;
}

// Short tables are indexed directly by the next `bits` bits.
struct flat {
    unsigned bits;
    std::span<const entry> entries;
};
struct flat_draft {
    unsigned bits;
    std::vector<entry> entries;
    consteval flat constexpr_runtime() && { return {bits, std::define_static_array(entries)}; }
};
consteval flat_draft flat_of(std::span<const code> source) {
    const auto codes = parse_codes(source);
    flat_draft v{};
    for (auto &c : codes)
        v.bits = std::max(v.bits, c.length);
    if (v.bits < 1 || v.bits > 16)
        throw "direct tables are indexed by at most 16 bits";
    v.entries.resize(std::size_t(1) << v.bits);
    for (auto &c : codes)
        place(v.entries, 0, v.bits, c.value, c.length, {c.a, c.b, std::uint8_t(c.length)});
    return v;
}

// Symbols with special meaning in the DCT tables.
inline constexpr std::uint8_t end_of_block = 0xFE, escape = 0xFF;
inline constexpr std::uint8_t quant = 1, forward = 2, backward = 4, pattern = 8, intra = 16;
// Address increment escape (+33).
inline constexpr std::uint8_t address_escape = 0xFF;

// B.1 macroblock_address_increment.
inline constexpr std::array<code, 34> address_codes{{
    {"1", 1, 0}, {"011", 2, 0}, {"010", 3, 0}, {"0011", 4, 0}, {"0010", 5, 0}, {"0001 1", 6, 0}, {"0001 0", 7, 0},
    {"0000 111", 8, 0}, {"0000 110", 9, 0}, {"0000 1011", 10, 0}, {"0000 1010", 11, 0}, {"0000 1001", 12, 0},
    {"0000 1000", 13, 0}, {"0000 0111", 14, 0}, {"0000 0110", 15, 0}, {"0000 0101 11", 16, 0},
    {"0000 0101 10", 17, 0}, {"0000 0101 01", 18, 0}, {"0000 0101 00", 19, 0}, {"0000 0100 11", 20, 0},
    {"0000 0100 10", 21, 0}, {"0000 0100 011", 22, 0}, {"0000 0100 010", 23, 0}, {"0000 0100 001", 24, 0},
    {"0000 0100 000", 25, 0}, {"0000 0011 111", 26, 0}, {"0000 0011 110", 27, 0}, {"0000 0011 101", 28, 0},
    {"0000 0011 100", 29, 0}, {"0000 0011 011", 30, 0}, {"0000 0011 010", 31, 0}, {"0000 0011 001", 32, 0},
    {"0000 0011 000", 33, 0}, {"0000 0001 000", address_escape, 0}}};
inline constexpr auto address = flat_of(address_codes);

// B.2-B.4 macroblock_type for I, P and B pictures.
inline constexpr std::array<code, 2> i_type_codes{{{"1", intra, 0}, {"01", intra | quant, 0}}};
inline constexpr std::array<code, 7> p_type_codes{{
    {"1", forward | pattern, 0}, {"01", pattern, 0}, {"001", forward, 0}, {"0001 1", intra, 0},
    {"0001 0", quant | forward | pattern, 0}, {"0000 1", quant | pattern, 0}, {"0000 01", quant | intra, 0}}};
inline constexpr std::array<code, 11> b_type_codes{{
    {"10", forward | backward, 0}, {"11", forward | backward | pattern, 0}, {"010", backward, 0},
    {"011", backward | pattern, 0}, {"0010", forward, 0}, {"0011", forward | pattern, 0}, {"0001 1", intra, 0},
    {"0001 0", quant | forward | backward | pattern, 0}, {"0000 11", quant | forward | pattern, 0},
    {"0000 10", quant | backward | pattern, 0}, {"0000 01", quant | intra, 0}}};
inline constexpr auto i_type = flat_of(i_type_codes);
inline constexpr auto p_type = flat_of(p_type_codes);
inline constexpr auto b_type = flat_of(b_type_codes);

// B.9 coded_block_pattern (4:2:0).
inline constexpr std::array<code, 64> pattern_codes{{
    {"111", 60, 0}, {"1101", 4, 0}, {"1100", 8, 0}, {"1011", 16, 0}, {"1010", 32, 0}, {"1001 1", 12, 0},
    {"1001 0", 48, 0}, {"1000 1", 20, 0}, {"1000 0", 40, 0}, {"0111 1", 28, 0}, {"0111 0", 44, 0},
    {"0110 1", 52, 0}, {"0110 0", 56, 0}, {"0101 1", 1, 0}, {"0101 0", 61, 0}, {"0100 1", 2, 0},
    {"0100 0", 62, 0}, {"0011 11", 24, 0}, {"0011 10", 36, 0}, {"0011 01", 3, 0}, {"0011 00", 63, 0},
    {"0010 111", 5, 0}, {"0010 110", 9, 0}, {"0010 101", 17, 0}, {"0010 100", 33, 0}, {"0010 011", 6, 0},
    {"0010 010", 10, 0}, {"0010 001", 18, 0}, {"0010 000", 34, 0}, {"0001 1111", 7, 0}, {"0001 1110", 11, 0},
    {"0001 1101", 19, 0}, {"0001 1100", 35, 0}, {"0001 1011", 13, 0}, {"0001 1010", 49, 0},
    {"0001 1001", 21, 0}, {"0001 1000", 41, 0}, {"0001 0111", 14, 0}, {"0001 0110", 50, 0},
    {"0001 0101", 22, 0}, {"0001 0100", 42, 0}, {"0001 0011", 15, 0}, {"0001 0010", 51, 0},
    {"0001 0001", 23, 0}, {"0001 0000", 43, 0}, {"0000 1111", 25, 0}, {"0000 1110", 37, 0},
    {"0000 1101", 26, 0}, {"0000 1100", 38, 0}, {"0000 1011", 29, 0}, {"0000 1010", 45, 0},
    {"0000 1001", 53, 0}, {"0000 1000", 57, 0}, {"0000 0111", 30, 0}, {"0000 0110", 46, 0},
    {"0000 0101", 54, 0}, {"0000 0100", 58, 0}, {"0000 0011 1", 31, 0}, {"0000 0011 0", 47, 0},
    {"0000 0010 1", 55, 0}, {"0000 0010 0", 59, 0}, {"0000 0001 1", 27, 0}, {"0000 0001 0", 39, 0},
    {"0000 0000 1", 0, 0}}};
inline constexpr auto coded_pattern = flat_of(pattern_codes);

// B.10 motion_code magnitude (the sign bit follows a nonzero code).
inline constexpr std::array<code, 17> motion_codes{{
    {"1", 0, 0}, {"01", 1, 0}, {"001", 2, 0}, {"0001", 3, 0}, {"0000 11", 4, 0}, {"0000 101", 5, 0},
    {"0000 100", 6, 0}, {"0000 011", 7, 0}, {"0000 0101 1", 8, 0}, {"0000 0101 0", 9, 0}, {"0000 0100 1", 10, 0},
    {"0000 0100 01", 11, 0}, {"0000 0100 00", 12, 0}, {"0000 0011 11", 13, 0}, {"0000 0011 10", 14, 0},
    {"0000 0011 01", 15, 0}, {"0000 0011 00", 16, 0}}};
inline constexpr auto motion = flat_of(motion_codes);

// B.12 and B.13 dct_dc_size for luminance and chrominance.
inline constexpr std::array<code, 12> dc_luma_codes{{
    {"100", 0, 0}, {"00", 1, 0}, {"01", 2, 0}, {"101", 3, 0}, {"110", 4, 0}, {"1110", 5, 0}, {"1111 0", 6, 0},
    {"1111 10", 7, 0}, {"1111 110", 8, 0}, {"1111 1110", 9, 0}, {"1111 1111 0", 10, 0}, {"1111 1111 1", 11, 0}}};
inline constexpr std::array<code, 12> dc_chroma_codes{{
    {"00", 0, 0}, {"01", 1, 0}, {"10", 2, 0}, {"110", 3, 0}, {"1110", 4, 0}, {"1111 0", 5, 0}, {"1111 10", 6, 0},
    {"1111 110", 7, 0}, {"1111 1110", 8, 0}, {"1111 1111 0", 9, 0}, {"1111 1111 10", 10, 0},
    {"1111 1111 11", 11, 0}}};
inline constexpr auto dc_luma = flat_of(dc_luma_codes);
inline constexpr auto dc_chroma = flat_of(dc_chroma_codes);

// B.14 DCT coefficients table zero (non-first form: "11s" is (0,1)). Long codes shared with B.15
// are in `long_codes`.
template<std::size_t A, std::size_t B>
consteval auto concat_codes(const std::array<code,A> &head, const std::array<code,B> &tail) {
    std::array<code,A+B> all{};
    std::ranges::copy(tail, std::ranges::copy(head, all.begin()).out);
    return all;
}

inline constexpr std::array<code, 70> long_codes{{
    {"0000 0001 1100", 3, 3}, {"0000 0001 0010", 4, 3}, {"0000 0001 1110", 6, 2}, {"0000 0001 0101", 7, 2},
    {"0000 0001 0001", 8, 2}, {"0000 0001 1111", 17, 1}, {"0000 0001 1010", 18, 1}, {"0000 0001 1001", 19, 1},
    {"0000 0001 0111", 20, 1}, {"0000 0001 0110", 21, 1}, {"0000 0000 1011 0", 1, 6},
    {"0000 0000 1010 1", 1, 7}, {"0000 0000 1010 0", 2, 5}, {"0000 0000 1001 1", 3, 4},
    {"0000 0000 1001 0", 5, 3}, {"0000 0000 1000 1", 9, 2}, {"0000 0000 1000 0", 10, 2},
    {"0000 0000 1111 1", 22, 1}, {"0000 0000 1111 0", 23, 1}, {"0000 0000 1110 1", 24, 1},
    {"0000 0000 1110 0", 25, 1}, {"0000 0000 1101 1", 26, 1}, {"0000 0000 0111 11", 0, 16},
    {"0000 0000 0111 10", 0, 17}, {"0000 0000 0111 01", 0, 18}, {"0000 0000 0111 00", 0, 19},
    {"0000 0000 0110 11", 0, 20}, {"0000 0000 0110 10", 0, 21}, {"0000 0000 0110 01", 0, 22},
    {"0000 0000 0110 00", 0, 23}, {"0000 0000 0101 11", 0, 24}, {"0000 0000 0101 10", 0, 25},
    {"0000 0000 0101 01", 0, 26}, {"0000 0000 0101 00", 0, 27}, {"0000 0000 0100 11", 0, 28},
    {"0000 0000 0100 10", 0, 29}, {"0000 0000 0100 01", 0, 30}, {"0000 0000 0100 00", 0, 31},
    {"0000 0000 0011 000", 0, 32}, {"0000 0000 0010 111", 0, 33}, {"0000 0000 0010 110", 0, 34},
    {"0000 0000 0010 101", 0, 35}, {"0000 0000 0010 100", 0, 36}, {"0000 0000 0010 011", 0, 37},
    {"0000 0000 0010 010", 0, 38}, {"0000 0000 0010 001", 0, 39}, {"0000 0000 0010 000", 0, 40},
    {"0000 0000 0011 111", 1, 8}, {"0000 0000 0011 110", 1, 9}, {"0000 0000 0011 101", 1, 10},
    {"0000 0000 0011 100", 1, 11}, {"0000 0000 0011 011", 1, 12}, {"0000 0000 0011 010", 1, 13},
    {"0000 0000 0011 001", 1, 14}, {"0000 0000 0001 0011", 1, 15}, {"0000 0000 0001 0010", 1, 16},
    {"0000 0000 0001 0001", 1, 17}, {"0000 0000 0001 0000", 1, 18}, {"0000 0000 0001 0100", 6, 3},
    {"0000 0000 0001 1010", 11, 2}, {"0000 0000 0001 1001", 12, 2}, {"0000 0000 0001 1000", 13, 2},
    {"0000 0000 0001 0111", 14, 2}, {"0000 0000 0001 0110", 15, 2}, {"0000 0000 0001 0101", 16, 2},
    {"0000 0000 0001 1111", 27, 1}, {"0000 0000 0001 1110", 28, 1}, {"0000 0000 0001 1101", 29, 1},
    {"0000 0000 0001 1100", 30, 1}, {"0000 0000 0001 1011", 31, 1}
}};

inline constexpr auto dct_zero_codes = concat_codes(std::array<code, 43>{{
    {"10", end_of_block, 0}, {"11", 0, 1}, {"0000 01", escape, 0}, {"011", 1, 1}, {"0100", 0, 2}, {"0101", 2, 1},
    {"0010 1", 0, 3}, {"0011 1", 3, 1}, {"0011 0", 4, 1}, {"0001 10", 1, 2}, {"0001 11", 5, 1}, {"0001 01", 6, 1},
    {"0001 00", 7, 1}, {"0000 110", 0, 4}, {"0000 100", 2, 2}, {"0000 111", 8, 1}, {"0000 101", 9, 1},
    {"0010 0110", 0, 5}, {"0010 0001", 0, 6}, {"0010 0101", 1, 3}, {"0010 0100", 3, 2}, {"0010 0111", 10, 1},
    {"0010 0011", 11, 1}, {"0010 0010", 12, 1}, {"0010 0000", 13, 1}, {"0000 0010 10", 0, 7},
    {"0000 0011 00", 1, 4}, {"0000 0010 11", 2, 3}, {"0000 0011 11", 4, 2}, {"0000 0010 01", 5, 2},
    {"0000 0011 10", 14, 1}, {"0000 0011 01", 15, 1}, {"0000 0010 00", 16, 1}, {"0000 0001 1101", 0, 8},
    {"0000 0001 1000", 0, 9}, {"0000 0001 0011", 0, 10}, {"0000 0001 0000", 0, 11}, {"0000 0001 1011", 1, 5},
    {"0000 0001 0100", 2, 4}, {"0000 0000 1101 0", 0, 12}, {"0000 0000 1100 1", 0, 13},
    {"0000 0000 1100 0", 0, 14}, {"0000 0000 1011 1", 0, 15}
}}, long_codes);
// B.15 DCT coefficients table one (intra blocks with intra_vlc_format = 1).
inline constexpr auto dct_one_codes = concat_codes(std::array<code, 43>{{
    {"0110", end_of_block, 0}, {"10", 0, 1}, {"0000 01", escape, 0}, {"010", 1, 1}, {"110", 0, 2},
    {"0010 1", 2, 1}, {"0111", 0, 3}, {"0011 1", 3, 1}, {"0001 10", 4, 1}, {"0011 0", 1, 2}, {"0001 11", 5, 1},
    {"0000 110", 6, 1}, {"0000 100", 7, 1}, {"1110 0", 0, 4}, {"0000 111", 2, 2}, {"0000 101", 8, 1},
    {"1111 000", 9, 1}, {"1110 1", 0, 5}, {"0001 01", 0, 6}, {"1111 001", 1, 3}, {"0010 0110", 3, 2},
    {"1111 010", 10, 1}, {"0010 0001", 11, 1}, {"0010 0101", 12, 1}, {"0010 0100", 13, 1}, {"0001 00", 0, 7},
    {"0010 0111", 1, 4}, {"1111 1100", 2, 3}, {"1111 1101", 4, 2}, {"0000 0010 0", 5, 2}, {"0000 0010 1", 14, 1},
    {"0000 0011 1", 15, 1}, {"0000 0011 01", 16, 1}, {"1111 011", 0, 8}, {"1111 100", 0, 9},
    {"0010 0011", 0, 10}, {"0010 0010", 0, 11}, {"0010 0000", 1, 5}, {"0000 0011 00", 2, 4},
    {"1111 1010", 0, 12}, {"1111 1011", 0, 13}, {"1111 1110", 0, 14}, {"1111 1111", 0, 15}
}}, long_codes);
inline constexpr auto dct_zero = vlc_of(dct_zero_codes);
inline constexpr auto dct_one = vlc_of(dct_one_codes);

// Scan orders (scan position -> raster index).
inline constexpr std::array<std::uint8_t, 64> zigzag{
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
    30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
inline constexpr std::array<std::uint8_t, 64> alternate{
    0,  8,  16, 24, 1,  9,  2,  10, 17, 25, 32, 40, 48, 56, 57, 49, 41, 33, 26, 18, 3,  11,
    4,  12, 19, 27, 34, 42, 50, 58, 35, 43, 51, 59, 20, 28, 5,  13, 6,  14, 21, 29, 36, 44,
    52, 60, 37, 45, 53, 61, 22, 30, 7,  15, 23, 31, 38, 46, 54, 62, 39, 47, 55, 63};
// Default intra quantiser matrix in raster order.
inline constexpr std::array<std::uint8_t, 64> default_intra{
    8,  16, 19, 22, 26, 27, 29, 34, 16, 16, 22, 24, 27, 29, 34, 37, 19, 22, 26, 27, 29, 34,
    34, 38, 22, 22, 26, 27, 29, 34, 37, 40, 22, 26, 27, 29, 32, 35, 40, 48, 26, 27, 29, 32,
    35, 40, 48, 58, 26, 27, 29, 34, 38, 46, 56, 69, 27, 29, 35, 38, 46, 56, 69, 83};
// quantiser_scale for q_scale_type 1 (Table 7-6); type 0 is twice the code.
inline constexpr std::array<std::uint8_t, 32> nonlinear_scale{0,  1,  2,  3,  4,  5,  6,  7,  8,  10, 12,
                                                               14, 16, 18, 20, 22, 24, 28, 32, 36, 40, 44,
                                                               48, 52, 56, 64, 72, 80, 88, 96, 104, 112};

consteval bool is_permutation(const std::array<std::uint8_t, 64> &s) {
    std::array<bool, 64> seen{};
    for (auto i : s) {
        if (i >= 64 || seen[i])
            return false;
        seen[i] = true;
    }
    return true;
}
static_assert(is_permutation(zigzag) && is_permutation(alternate));
}
