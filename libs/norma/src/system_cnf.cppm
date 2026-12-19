export module norma:system_cnf;
import std;
import hoshino;
import :binary;
import :limits;
import :source;
import :error;
import :disc_paths;
import :iso9660;

export namespace norma {
class system_cnf {
    std::string boot2_, boot_, version_, video_;
    std::vector<std::pair<std::string, std::string>> extra_;

  public:
    static result<system_cnf> parse(const source &src, limits lim = {}) {
        auto data = src.materialize(lim.config_bytes)??;
        auto s = text_view(data);
        if (s.starts_with("\xef\xbb\xbf"))
            s.remove_prefix(3);
        system_cnf c;
        while (!s.empty()) {
            auto pos = data.size() - s.size();
            auto row = hoshino::ascii::trim(hoshino::ascii::next_line(s));
            if (row.empty())
                continue;
            auto eq = row.find('=');
            auto bad = fail(error_code::invalid_record, operation::config, src.origin() + pos);
            if (row.size() > lim.line_bytes || eq == row.npos || row.contains(char{}))
                return bad;
            auto k = hoshino::ascii::trim(row.substr(0, eq)), v = hoshino::ascii::trim(row.substr(eq + 1));
            if (v.starts_with('"')) {
                if (v.size() < 2 || !v.ends_with('"'))
                    return bad;
                v = v.substr(1, v.size() - 2);
            }
            if (k.empty() || k.find_first_of(" \t") != k.npos || v.empty() || v.contains('"'))
                return bad;
            std::array<char, 10> text;
            auto dest = match (detail::keyword(k, text)) -> std::string* {
                case "BOOT2" => &c.boot2_;
                case "BOOT" => &c.boot_;
                case "VER" => &c.version_;
                case "VMODE" => &c.video_;
                case _ => nullptr;
            };
            if (!dest) {
                if (c.extra_.size() >= lim.records)
                    return fail(error_code::capacity_exceeded, operation::config, pos);
                c.extra_.emplace_back(k, v);
            } else {
                if (!dest->empty() && *dest != v)
                    return bad;
                *dest = v;
            }
        }
        return c;
    }
    std::string_view boot() const { return boot2_; }
    std::string_view legacy_boot() const { return boot_; }
    std::string_view version() const { return version_; }
    std::string_view video_mode() const { return video_; }
    const auto &unknown() const { return extra_; }
    result<std::string_view> boot_path() const {
        std::string_view p = boot2_;
        if (p.empty())
            return fail(error_code::not_found, operation::config);
        if (!hoshino::ascii::iequals(p.substr(0, 7), "cdrom0:"))
            return fail(error_code::unsupported_feature, operation::config);
        p.remove_prefix(7);
        if (p.starts_with('/') || p.starts_with('\\'))
            p.remove_prefix(1);
        if (!detail::relative(p))
            return fail(error_code::invalid_path, operation::config);
        return p;
    }
    result<file_id> validate(const iso9660 &fs) const {
        auto h = fs.find(boot_path()??)??;
        auto r = fs.stat(h)??;
        if (r.directory())
            return fail(error_code::invalid_path, operation::config);
        return h;
    }
};
}
