export module norma:cue;
import std;
import hoshino;
import :limits;
import :error;
import :binary;
import :disc_paths;

export namespace norma {
namespace detail {
// A cue sheet command, matched case-insensitively.
enum class cue_command { comment, file, track, index, pregap, unknown };
// The longest keyword is MODE1/2048. Longer tokens cannot be known commands.
constexpr std::string_view keyword(std::string_view key, std::array<char, 10> &text) {
    if (key.size() > text.size()) return {};
    for (std::size_t i = 0; i < key.size(); ++i) text[i] = hoshino::ascii::upper(key[i]);
    return {text.data(), key.size()};
}
constexpr cue_command command_of(std::string_view key) {
    using enum cue_command;
    if (key.empty()) return comment;
    std::array<char, 10> text;
    return match (keyword(key, text)) -> cue_command {
        case "REM" or "TITLE" or "PERFORMER" => comment;
        case "FILE" => file;
        case "TRACK" => track;
        case "INDEX" => index;
        case "PREGAP" => pregap;
        case _ => unknown;
    };
}
}
enum class layout { cooked, mode1, mode2 };
namespace detail {
constexpr std::optional<layout> track_layout(std::string_view s) {
    std::array<char, 10> text;
    return match (keyword(s, text)) -> std::optional<layout> {
        case "MODE1/2048" => layout::cooked;
        case "MODE1/2352" => layout::mode1;
        case "MODE2/2352" => layout::mode2;
        case _ => std::nullopt;
    };
}
}
struct cue {
    std::string filename;
    layout mode{};
    size index{}, pregap{}, stored_gap{};
    bool has_zero{};
    static result<cue> parse(std::string_view input, limits lim = {}) {
        using namespace detail;
        if (input.size() > lim.cue_bytes)
            return fail(error_code::capacity_exceeded, operation::cue);
        if (input.starts_with("\xef\xbb\xbf"))
            input.remove_prefix(3);
        cue out;
        bool track = false, zero = false, one = false, gap = false;
        unsigned row = 0;
        while (!input.empty()) {
            ++row;
            auto bad = fail(error_code::invalid_record, operation::cue, 0, 0, 0, row);
            auto raw = hoshino::ascii::next_line(input);
            if (raw.size() > lim.line_bytes || raw.contains(char{}))
                return bad;
            auto s = hoshino::ascii::trim(raw), key = hoshino::ascii::take_token(s);
            const auto command = command_of(key);
            match (command) {
            case cue_command::comment => {}
            case cue_command::file => {
                if (!out.filename.empty())
                    return fail(error_code::unsupported_feature, operation::cue);
                if (s.starts_with('"')) {
                    s.remove_prefix(1);
                    auto end = s.find('"');
                    if (end == s.npos)
                        return bad;
                    out.filename = s.substr(0, end);
                    s = hoshino::ascii::trim(s.substr(end + 1));
                } else
                    out.filename = hoshino::ascii::take_token(s);
                if (!relative(out.filename, lim.sibling_track))
                    return fail(error_code::invalid_path, operation::cue, 0, 0, 0, row);
                if (!hoshino::ascii::iequals(s, "BINARY"))
                    return bad;
            }
            case cue_command::track => {
                if (track || out.filename.empty() || hoshino::ascii::take_token(s) != "01")
                    return fail(error_code::unsupported_feature, operation::cue);
                auto mode = track_layout(s);
                if (!mode)
                    return fail(error_code::unsupported_format, operation::cue);
                out.mode = *mode;
                track = true;
            }
            case cue_command::index or cue_command::pregap => {
                if (!track || one)
                    return bad;
                const bool pregap = command == cue_command::pregap;
                auto id = pregap ? std::string_view{} : hoshino::ascii::take_token(s);
                if (s.size() != 8 || s[2] != ':' || s[5] != ':')
                    return bad;
                for (unsigned i : {0, 1, 3, 4, 6, 7})
                    if (s[i] < '0' || s[i] > '9')
                        return bad;
                auto value = [&](unsigned i) { return 10 * (s[i] - '0') + s[i + 1] - '0'; };
                if (value(3) >= 60 || value(6) >= 75)
                    return bad;
                size frames = (value(0) * 60 + value(3)) * 75 + value(6);
                if (pregap && !gap && !zero) {
                    out.pregap = frames;
                    gap = true;
                } else if (id == "00" && !zero) {
                    out.stored_gap = frames;
                    out.has_zero = zero = true;
                } else if (id == "01" && frames >= out.stored_gap) {
                    out.index = frames;
                    one = true;
                    if (zero)
                        out.stored_gap = frames - out.stored_gap;
                } else
                    return bad;
            }
            case cue_command::unknown => return fail(error_code::unsupported_feature, operation::cue, 0, 0, 0, row);
            };
        }
        if (!one)
            return fail(error_code::invalid_header, operation::cue);
        return out;
    }
};
}
