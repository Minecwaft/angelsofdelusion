export module hoshino:tools;
import std;
import :result;
import :reflection;

export import :text;

export namespace hoshino::cli {
struct flag {
    std::string_view spelling, value, help;
    bool internal{};
    consteval flag(std::string_view s, std::string_view v, std::string_view h)
        : spelling(std::define_static_string(s)), value(std::define_static_string(v)), help(std::define_static_string(h)) {}
    consteval flag(std::string_view s, bool hidden = false) : flag(s, {}, {}) { internal = hidden; }
};
struct usage_error { std::string_view what, argument; };

template<class T> constexpr bool parse_value(std::string_view text, T &out) {
    if constexpr (std::same_as<T, bool>) {
        out = true;
        return text.empty();
    } else if constexpr (std::same_as<T, std::string_view>) {
        out = text;
        return !text.empty();
    } else if constexpr (std::is_arithmetic_v<T>) {
        if (text.empty()) return false;
        auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
        if (ec != std::errc{} || end != text.data() + text.size()) return false;
        if constexpr (std::floating_point<T>) return std::isfinite(out) && out >= 0;
        return true;
    } else if constexpr (std::is_enum_v<T>) {
        if (case {auto v} = reflection::enum_from_name<T>(text)) { out = v; return true; }
        return false;
    } else if constexpr (requires { out.emplace(); }) {
        return parse_value(text, out.emplace());
    } else if constexpr (requires { out.emplace_back(); }) {
        return parse_value(text, out.emplace_back());
    } else {
        return parse_option(text, out);
    }
}

// Parse borrowed argument strings. Hooks for flags with optional or multiple
// values live with their owning tool. No option may escape the argv lifetime.
template<class Options, class Args, class Read>
result<Options, usage_error> parse(const Args &args, Read read, bool unique = false) {
    using namespace std::meta;
    constexpr auto members = std::define_static_array(nonstatic_data_members_of(^^Options, access_context::unprivileged()));
    std::array<bool, members.size()> seen{};
    Options out;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view arg = args[i];
        const auto eq = arg.find('=');
        auto name = arg.substr(0, eq);
        bool known = false;
        template for (constexpr auto j : std::views::iota(0uz, members.size())) {
            constexpr auto m = members[j];
            constexpr auto f = extract<flag>(annotations_of_with_type(m, ^^flag).at(0));
            if (!known && name == f.spelling) {
                if (unique && seen[j]) return std::unexpected(usage_error{"duplicate option", arg});
                known = seen[j] = true;
                std::optional<std::string_view> attached;
                if (eq != arg.npos) attached = arg.substr(eq + 1);
                auto take = [&]() -> std::optional<std::string_view> {
                    if (attached) return std::exchange(attached, std::nullopt);
                    if (i + 1 >= args.size()) return {};
                    return std::string_view(args[++i]);
                };
                if (!read(out.[:m:], attached, take))
                    return std::unexpected(usage_error{"missing or invalid value for", arg});
            }
        }
        if (!known) return std::unexpected(usage_error{"unknown option", arg});
    }
    return out;
}
struct read_value {
    bool operator()(bool &out, auto attached, auto &) const {
        if (attached) return false;
        out = true;
        return true;
    }
    template<class T> bool operator()(T &out, auto, auto &take) const {
        auto s = take();
        return s && parse_value(*s, out);
    }
};
template<class Options, class Read = read_value>
result<Options, usage_error> parse(int argc, char **argv, Read read = {}) {
    return parse<Options>(std::span<char *const>(argv, std::size_t(argc)).subspan(argc > 0), read);
}
template<class Options> consteval std::string usage_of() {
    using namespace std::meta;
    std::string text = "usage: runner [options]\n";
    for (auto m : nonstatic_data_members_of(^^Options, access_context::unprivileged())) {
        auto f = extract<flag>(annotations_of_with_type(m, ^^flag).at(0));
        if (f.internal) continue;
        std::string left = "  ";
        left += f.spelling;
        if (!f.value.empty()) { left += " "; left += f.value; }
        left.resize(std::max<std::size_t>(left.size() + 2, 26), ' ');
        text += left;
        text += f.help;
        text += '\n';
    }
    return text;
}
}
