import std;
import hoshino;
import norma.report;
import doro;

namespace tool {
using namespace norma;
using sv = std::string_view;
using args = std::span<const std::string>;
constexpr auto usage = R"(norma_tool [--json] <command>
  report <image> [--quick] --output <file> [--overwrite]
  info <image> | list <image> [path] | tree <image> [path] | stat <image> <path>
  verify <image> [--full] [--path-tables]
  fingerprint <image>
  hash <image> (--physical | --logical | --file <path>) [--expect <xxh128>]
  extract <image> <path> --output <destination>
  inspect <file> [--format auto|system-cnf|elf32|tim2|vag]
  inspect-disc <image> <path> [--format auto|system-cnf|elf32|tim2|vag])";
void quoted(sv s) {
    std::print("\"");
    for (unsigned char c : s) {
        if (c < 32 || c >= 127)
            std::print("\\u{:04x}", unsigned(c));
        else if (c == '"' || c == '\\')
            std::print("\\{}", char(c));
        else
            std::print("{}", char(c));
    }
    std::print("\"");
}
struct output {
    bool json, first = true;
    explicit output(bool j) : json(j) {
        if (json)
            std::print("[");
    }
    ~output() {
        if (json)
            std::println("]");
    }
    template <class T> void emit(const T &row) {
        if (json)
            std::print("{}{{", first ? "" : ",");
        first = false;
        unsigned i = 0;
        template for (constexpr auto f : std::define_static_array(
                          std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::current()))) {
            auto key = std::meta::identifier_of(f);
            auto &v = row.[:f:];
            if (json) {
                if (i++)
                    std::print(",");
                quoted(key);
                std::print(":");
            } else
                std::print("{}=", key);
            if constexpr (std::integral<std::remove_cvref_t<decltype(v)>>)
                std::print("{}", v);
            else if (json)
                quoted(v);
            else
                std::print("{}", v);
            if (!json)
                std::print(" ");
        }
        if (json)
            std::print("}}");
        else
            std::println();
    }
};
auto usage_error() { return fail(error_code::invalid_argument, operation::open); }
result<void> inspect(source s, sv name, args options, output &out, trace log) {
    sv fmt = "auto";
    if (options.size() == 2 && options[0] == "--format")
        fmt = options[1];
    else if (!options.empty())
        return usage_error();
    if (fmt == "auto") {
        auto magic = s.load<4>()??;
        sv sig = text_view(magic);
        if (sig == "TIM2")
            fmt = "tim2";
        else if (sig == "VAGp")
            fmt = "vag";
        else if (sig == "\177ELF")
            fmt = "elf32";
        else {
            auto base = name.substr(name.find_last_of("/\\") + 1);
            if (!detail::iso_match("SYSTEM.CNF", base))
                return fail(error_code::unsupported_format, operation::open);
            fmt = "system-cnf";
        }
    }
    if (fmt == "system-cnf") {
        auto c = system_cnf::parse(s)??;
        struct row {
            sv format, boot2, boot, version, video;
        };
        out.emit(row{fmt, c.boot(), c.legacy_boot(), c.version(), c.video_mode()});
        struct field {
            sv key, value;
        };
        for (auto &[k, v] : c.unknown())
            out.emit(field{k, v});
    } else if (fmt == "elf32") {
        auto e = elf32::open(s)??;
        out.emit(e.info());
        for (auto &p : e.program_headers())
            out.emit(p);
        struct section {
            sv name;
            unsigned type, address, file, length;
        };
        unsigned i = 0;
        for (auto &r : e.section_headers()) {
            auto n = e.section_name(i++);
            out.emit(section{n.value_or(""), r.type, r.address, r.file, r.length});
        }
    } else if (fmt == "tim2") {
        auto t = tim2::open(s)??;
        for (unsigned i = 0; i < t.count(); ++i) {
            auto p = t.picture(i)??;
            out.emit(p.info());
        }
    } else if (fmt == "vag") {
        auto a = vag::open(s)??;
        struct row {
            sv format, name;
            unsigned version, rate, frames;
            size capacity, padding;
        };
        out.emit(
            row{fmt, a.name(), a.version(), a.sample_rate(), a.frame_count(), a.sample_capacity(), a.padding()});
        std::vector<std::byte> scratch(scratch_size);
        auto loop = a.markers(scratch)??;
        if (loop)
            out.emit(*loop);
    } else
        return usage_error();
    log.on_trace({event_kind::parsed, s.length()});
    return {};
}
result<void> run(args a, output &out, trace log) {
    if (a.size() < 2)
        return usage_error();
    auto cmd = sv(a[0]);
    auto path = file_path(a[1]);
    auto rest = a.subspan(2);
    if (cmd == "report") return report_command(a);
    if (cmd == "inspect")
        return inspect(open_file(path, {}, log)??, a[1], rest, out, log);
    if (cmd != "fingerprint" && cmd != "info" && cmd != "list" && cmd != "tree" && cmd != "stat" &&
        cmd != "hash" && cmd != "verify" && cmd != "extract" && cmd != "inspect-disc")
        return usage_error();
    auto d = disc::open(path, {}, log)??;
    std::vector<std::byte> scratch(scratch_size);
    if (cmd == "hash") {
        if (rest.empty())
            return usage_error();
        auto mode = sv(rest[0]);
        rest = rest.subspan(1);
        source data;
        if (mode == "--physical")
            data = d.physical();
        else if (mode == "--logical")
            data = d.logical();
        else if (mode == "--file" && !rest.empty()) {
            auto fs = iso9660::mount(d, {}, log)??;
            data = fs.open(fs.find(rest[0])??)??;
            rest = rest.subspan(1);
        } else
            return usage_error();
        sv expected;
        if (!rest.empty()) {
            if (rest.size() != 2 || rest[0] != "--expect" || rest[1].size() != 32 ||
                rest[1].find_first_not_of("0123456789abcdefABCDEF") != sv::npos)
                return usage_error();
            expected = rest[1];
        }
        auto actual = hex(xxh128(data, scratch, log)??);
        struct row {
            sv domain, xxh128, expected;
            size bytes;
        };
        out.emit(row{mode, actual, expected, data.length()});
        if (!expected.empty() && !hoshino::ascii::iequals(actual, expected))
            return fail(error_code::checksum_mismatch, operation::hash);
        return {};
    }
    auto fs = iso9660::mount(d, {}, log)??;
    if (cmd == "fingerprint") {
        if (!rest.empty())
            return usage_error();
        auto f = fingerprint(d, fs)??;
        struct row {
            sv algorithm, digest;
            unsigned version, components;
            size logical_bytes;
            sv scope;
        };
        auto value = hex(f.digest);
        out.emit(row{"XXH3-128", value, f.format_version, f.components, f.logical_bytes,
                     "sampled metadata only, compare full contents with hash"});
        return {};
    }
    if (cmd == "info") {
        if (!rest.empty())
            return usage_error();
        auto t = d.describe();
        struct row {
            sv label, layout;
            size sectors, physical, logical, entries;
            unsigned stride, payload;
        };
        out.emit(row{fs.label(), report_enum(t.mode), t.sectors, d.physical().length(), d.logical().length(),
                     fs.records().size() - 1, t.stride, t.payload});
        return {};
    }
    if (cmd == "verify") {
        bool full = false, require = false;
        for (auto &arg : rest) {
            if (arg == "--full" && !full)
                full = true;
            else if (arg == "--path-tables" && !require)
                require = true;
            else
                return usage_error();
        }
        auto tables =
            verify_path_tables(fs, require ? path_table_policy::require : path_table_policy::verify_if_present)??;
        auto boot = fs.find("SYSTEM.CNF");
        if (boot) {
            auto cnf = system_cnf::parse(fs.open(*boot)??)??;
            cnf.validate(fs)??;
        } else if (boot.error().code != error_code::not_found)
            return std::unexpected(boot.error());
        auto visit = [](bytes) -> result<void> { return {}; };
        if (full) {
            d.logical().stream(scratch, visit)??;
            for (unsigned i = 1; i < fs.records().size(); ++i)
                if (!fs.records()[i].directory()) {
                    auto file = fs.open(fs.id(i))??;
                    file.stream(scratch, visit)??;
                }
        }
        struct row {
            sv verified;
            unsigned path_tables;
            bool boot_checked;
            size entries;
        };
        out.emit(row{full ? "sectors and files" : "structure", tables, bool(boot), fs.records().size() - 1});
        return {};
    }
    if (rest.empty() && cmd != "list" && cmd != "tree")
        return usage_error();
    auto h = fs.find(rest.empty() ? sv("/") : sv(rest.front()))??;
    if (cmd == "inspect-disc")
        return inspect(fs.open(h)??, rest[0], rest.subspan(1), out, log);
    if (cmd == "extract") {
        if (rest.size() != 3 || rest[1] != "--output")
            return usage_error();
        auto file = fs.open(h)??;
        extract(file, file_path(rest[2]), scratch, log)??;
        struct row {
            size extracted;
        };
        out.emit(row{file.length()});
        return {};
    }
    if (rest.size() > 1)
        return usage_error();
    auto show = [&](unsigned i) -> result<void> {
        auto r = fs.records()[i];
        auto pieces = fs.extents(fs.id(i))??;
        std::string name;
        for (unsigned n = i; n; n = fs.records()[n].parent)
            name = std::format("/{}{}", fs.name(n), name);
        struct row {
            sv path;
            bool directory;
            size bytes, lba, extents;
        };
        out.emit(row{name.empty() ? sv("/") : sv(name), r.directory(), r.length, pieces.front().begin / 2048,
                     pieces.size()});
        if (cmd == "stat")
            for (auto piece : pieces)
                out.emit(piece);
        return {};
    };
    if (cmd == "stat")
        return show(h.slot);
    auto walk = [&](this auto &&self, unsigned i) -> result<void> {
        auto r = fs.records()[i];
        if (!r.directory())
            return fail(error_code::invalid_path, operation::lookup);
        for (unsigned j = r.first_child; j < r.first_child + r.children; ++j) {
            show(j)??;
            if (cmd == "tree" && fs.records()[j].directory())
                self(j)??;
        }
        return {};
    };
    return walk(h.slot);
}
int code(error_code c) {
    using enum error_code;
    switch (c) {
    case not_found:
    case io_failure:
    case output_exists:
        return 1;
    case invalid_argument:
        return 2;
    case unsupported_format:
    case unsupported_feature:
        return 3;
    case checksum_mismatch:
        return 5;
    case capacity_exceeded:
    case insufficient_buffer:
        return 6;
    default:
        return 4;
    }
}
}
int wmain(int argc, wchar_t **argv) {
    using namespace tool;
    if (argc == 2 && std::wstring_view(argv[1]) == L"--help") {
        std::println("{}", usage);
        return 0;
    }
    bool json = false;
    std::vector<std::string> a;
    for (int i = 1; i < argc; ++i) {
        auto u = std::filesystem::path(argv[i]).u8string();
        if (u == u8"--json")
            json = true;
        else
            a.emplace_back(reinterpret_cast<const char *>(u.data()), u.size());
    }
    if (!doro::start())
        return 1;
    auto log = doro::trace<event>();
    output out(json);
    auto r = run(a, out, log);
    if (!r) {
        auto e = r.error();
        int status = code(e.code);
        log.on_trace({status == 6   ? event_kind::capacity
                      : status == 3 ? event_kind::unsupported
                                    : event_kind::invalid,
                      e.at});
        struct row {
            sv error, operation;
            size offset, expected, observed;
            unsigned record;
            int platform;
            size completed;
        };
        out.emit(row{report_enum(e.code), report_enum(e.where), e.at, e.expected, e.observed, e.record,
                     e.platform.value(), e.completed});
    }
    auto stopped = doro::stop();
    return !r ? code(r.error().code) : !stopped;
}
