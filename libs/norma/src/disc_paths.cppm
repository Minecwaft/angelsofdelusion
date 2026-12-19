export module norma:disc_paths;
import std;
import hoshino;
import :limits;

export namespace norma {
namespace detail {
inline bool relative(std::string_view s, bool sibling = false) {
    if (s.empty() || s.find_first_of(":\"<>|?*") != s.npos || s.back() == '/' || s.back() == '\\')
        return false;
    for (unsigned char c : s)
        if (c < 32)
            return false;
    while (!s.empty()) {
        auto p = s.substr(0, s.find_first_of("/\\"));
        if (sibling && p.size() < s.size() && p != ".")
            return false;
        if (p.empty() || p == ".." || p.back() == ' ' || (p.back() == '.' && p != "."))
            return false;
        auto stem = p.substr(0, p.find('.'));
        while (stem.ends_with(' '))
            stem.remove_suffix(1);
        if (hoshino::ascii::iequals(stem, "CON") || hoshino::ascii::iequals(stem, "NUL") || hoshino::ascii::iequals(stem, "AUX") || hoshino::ascii::iequals(stem, "PRN") ||
            hoshino::ascii::iequals(stem, "CONIN$") || hoshino::ascii::iequals(stem, "CONOUT$") ||
            (stem.size() == 4 && (hoshino::ascii::iequals(stem.substr(0, 3), "LPT") || hoshino::ascii::iequals(stem.substr(0, 3), "COM")) &&
             stem[3] >= '0' && stem[3] <= '9'))
            return false;
        s.remove_prefix(p.size() + (p.size() < s.size()));
    }
    return true;
}

constexpr std::string_view stem(std::string_view s) {
    auto name = s;
    size n = 0;
    while (n < s.size() && s[n] != ';')
        ++n;
    name.remove_suffix(s.size() - n);
    if (name.ends_with('.'))
        name.remove_suffix(1);
    return name;
}
constexpr std::string_view component(std::string_view &path) {
    auto part = path.substr(0, path.find_first_of("/\\"));
    path.remove_prefix(part.size() + (part.size() < path.size()));
    return part;
}
[[=hoshino::pure]] constexpr size path_key(std::string_view s) {
    hoshino::fnv64 key;
    for (char c : stem(s)) key.mix(static_cast<unsigned char>(hoshino::ascii::upper(c)));
    return key.h;
}
}
template <std::size_t N> using fixed_path = hoshino::fixed_string<N>;
template <fixed_path S> struct prepared_path {
    struct part {
        unsigned start, length;
        size key;
    };
    std::array<part, sizeof(S.data)> parts{};
    unsigned count{};
    consteval prepared_path() {
        std::string_view path(S.data, sizeof(S.data) - 1);
        if (path.contains(char{}))
            throw "invalid ISO literal";
        while (!path.empty()) {
            auto p = detail::component(path);
            if (p.empty() || p == ".")
                continue;
            if (p == "..")
                throw "invalid ISO literal";
            parts[count++] = {unsigned(p.data() - S.data), unsigned(p.size()), detail::path_key(p)};
        }
    }
    constexpr std::string_view name(unsigned i) const { return {S.data + parts[i].start, parts[i].length}; }
};
template <fixed_path S> inline constexpr prepared_path<S> iso_path{};
template <fixed_path... S> struct asset_paths {};
template <fixed_path... S> inline constexpr asset_paths<S...> asset_set{};
}
