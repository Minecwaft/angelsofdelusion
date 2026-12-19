export module hoshino:text;
import std;

export namespace hoshino::ascii {
constexpr char upper(char c) { return c >= 'a' && c <= 'z' ? char(c - 32) : c; }
constexpr bool iequals(std::string_view a, std::string_view b) {
    return std::ranges::equal(a, b, [](char x, char y) { return upper(x) == upper(y); });
}
inline std::string_view trim(std::string_view v) {
    auto i = v.find_first_not_of(" \t\r");
    return i == v.npos ? std::string_view{} : v.substr(i, v.find_last_not_of(" \t\r") - i + 1);
}
inline std::string_view take_token(std::string_view &v) {
    auto s = v.substr(0, v.find_first_of(" \t"));
    v = trim(v.substr(s.size()));
    return s;
}
inline std::string_view next_line(std::string_view &v) {
    auto s = v.substr(0, v.find('\n'));
    v.remove_prefix(s.size() + (s.size() < v.size()));
    return s;
}
}

export namespace hoshino {
struct text_buffer {
    char *data;
    std::size_t capacity, used = 0;
    constexpr text_buffer(char *storage, std::size_t capacity) noexcept : data(storage), capacity(capacity) {}
    constexpr text_buffer &put(std::string_view s) noexcept {
        const auto n = std::min(s.size(), capacity - used);
        if (n) std::memcpy(data + used, s.data(), n);
        used += n;
        truncated |= n != s.size();
        return *this;
    }
    constexpr text_buffer &put(char c) noexcept { return put(std::string_view(&c, 1)); }
    template<std::integral I> requires (!std::same_as<I, bool>)
    constexpr text_buffer &put(I v) noexcept {
        char digits[32];
        auto [end, ec] = std::to_chars(digits, digits + sizeof digits, v);
        return put(std::string_view(digits, end));
    }
    text_buffer &put(double v, int precision) noexcept {
        char digits[64];
        auto [end, ec] = std::to_chars(digits, digits + sizeof digits, v, std::chars_format::fixed, precision);
        return ec == std::errc{} ? put(std::string_view(digits, end)) : put("?");
    }
    constexpr std::string_view view() const noexcept { return {data, used}; }
    constexpr void clear() noexcept { used = 0, truncated = false; }
    bool truncated = false;
    constexpr char *end() const noexcept { return data + used; }
};
constexpr bool glob(std::string_view pattern, std::string_view text) noexcept {
    std::size_t p = 0, t = 0, star = std::string_view::npos, mark = 0;
    while (t < text.size()) {
        if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            mark = t;
            continue;
        }
        if (p < pattern.size()) {
            char want = pattern[p];
            std::size_t width = 1;
            if (want == '\\' && p + 1 < pattern.size())
                want = pattern[p + 1], width = 2;
            if ((pattern[p] == '?' && width == 1) || want == text[t]) {
                p += width;
                ++t;
                continue;
            }
        }
        if (star == std::string_view::npos)
            return false;
        p = star + 1;
        t = ++mark;
    }
    while (p < pattern.size() && pattern[p] == '*')
        ++p;
    return p == pattern.size();
}
}

export namespace hoshino {
// "0xC0000005" for native statuses, decimal for small exit codes.
constexpr std::string_view status_text(std::span<char, 16> buffer, std::uint32_t status) noexcept {
    std::size_t n = 0;
    if (status > 0xFFFF) {
        buffer[n++] = '0';
        buffer[n++] = 'x';
        for (int shift = 28; shift >= 0; shift -= 4)
            buffer[n++] = "0123456789ABCDEF"[(status >> shift) & 15];
    } else {
        char digits[8];
        int d = 0;
        do {
            digits[d++] = static_cast<char>('0' + status % 10);
            status /= 10;
        } while (status);
        while (d)
            buffer[n++] = digits[--d];
    }
    return {buffer.data(), n};
}

struct two_digits { unsigned value; };
template<std::size_t N>
char *label_text(char (&out)[N], auto... fields) noexcept {
    hoshino::text_buffer text(out, N);
    auto append = [&](auto field) {
        if constexpr (std::same_as<decltype(field), two_digits>) {
            if (field.value < 10) text.put('0');
            text.put(field.value);
        } else text.put(field);
    };
    (append(fields), ...);
    return text.end();
}
}
