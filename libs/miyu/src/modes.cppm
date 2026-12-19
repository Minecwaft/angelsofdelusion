export module miyu.modes;
import std;

export namespace miyu {
enum class overlay_mode : unsigned { widgets = 8, glass, blur = 11, resolve, resolve_filtered };

// GLSL constants, one `const uint DRAW_<NAME> = <value>u;` per enumerator.
template<class Mode> consteval std::string_view glsl_constants() {
    std::string out = "// Generated from reflected draw modes.\n";
    template for (constexpr auto e : std::meta::enumerators_of(^^Mode)) {
        out += "const uint DRAW_";
        for (char c : std::meta::identifier_of(e)) out += c >= 'a' && c <= 'z' ? char(c - 'a' + 'A') : c;
        out += " = " + std::to_string(unsigned([:e:])) + "u;\n";
    }
    return std::define_static_string(out);
}

template<class Mode> int write_modes(int argc, char **argv) {
    if (argc != 2) return 2;
    constexpr auto text = glsl_constants<Mode>();
    const std::filesystem::path out(argv[1]);
    if (std::ifstream in(out, std::ios::binary); in) {
        std::string current{std::istreambuf_iterator<char>(in), {}};
        if (current == text) return 0;
    }
    std::ofstream file(out, std::ios::binary | std::ios::trunc);
    file.write(text.data(), std::streamsize(text.size()));
    return file ? 0 : 1;
}
}
