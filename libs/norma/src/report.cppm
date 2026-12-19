export module norma.report:report;
import std;
import hoshino;
import norma;
import :identify;
import :coverage;

export namespace norma {
inline path file_path(std::string_view v) {
    return path(std::u8string_view(reinterpret_cast<const char8_t *>(v.data()), v.size()));
}
struct report_options {
    bool quick{}, overwrite{}, research{};
};
inline std::string decimal(size v) {
    auto s = std::to_string(v);
    for (auto i = int(s.size()) - 3; i > 0; i -= 3)
        s.insert(i, ",");
    return s;
}
inline std::string escaped(std::string_view s) {
    std::string out;
    for (unsigned char c : s)
        if (c >= 32 && c < 127 && c != '\\')
            out += char(c);
        else if (c == '\\')
            out += "\\\\";
        else
            out += std::format("\\x{:02X}", c);
    return out;
}
template <class E> constexpr std::string_view report_enum(E v) noexcept {
    return hoshino::reflection::enum_name(v);
}
class report_text {
    writer write_;
    std::optional<std::function_ref<void(unsigned)>> heading_;
    std::string pending_;
    result<void> status_{};
    void append(std::string_view s) {
        if (!status_)
            return;
        pending_.append(s);
        if (pending_.size() >= 65536)
            flush();
    }

  public:
    template<class Handler> void on_heading(Handler &handler) { heading_.emplace(handler); }
    report_options options;
    unsigned issues{};
    std::vector<std::byte> scratch = std::vector<std::byte>(scratch_size);
    // Keep the callable alive until the last finish(). Reject temporary lambdas.
    template<class Sink> explicit report_text(Sink &write, report_options opt = {}) : write_(write), options(opt) {}
    void flush() {
        if (status_ && !pending_.empty())
            status_ = write_(as_bytes(pending_));
        pending_.clear();
    }
    result<void> finish() {
        flush();
        return status_;
    }
    void line(std::string_view s = {}) {
        unsigned width = 132;
        while (s.size() > width) {
            append(s.substr(0, width));
            append("\n        ");
            s.remove_prefix(width);
            width = 124;
        }
        append(s);
        append("\n");
    }
    template <class... T> void row(std::format_string<T...> f, T &&...args) {
        line(std::format(f, std::forward<T>(args)...));
    }
    void heading(unsigned n, std::string_view title) {
        if (heading_) {
            flush();
            (*heading_)(n);
        }
        line();
        line(std::string(132, '='));
        row("  {:02}   {}", n, title);
        line(std::string(132, '-'));
    }
    void issue(failure e) {
        ++issues;
        row("  ! {} / {}  offset {:#x}  record {}  expected {}  observed {}", report_enum(e.where),
            report_enum(e.code), e.at, e.record, e.expected, e.observed);
    }
    void check(result<void> r) {
        if (!r)
            issue(r.error());
    }
};
using report_extension = std::optional<std::function_ref<result<void>(report_text &, const iso9660 &)>>;
namespace atlas {
using sv = std::string_view;
inline std::string filename(const path &p) {
    auto u = p.filename().u8string();
    return escaped({reinterpret_cast<const char *>(u.data()), u.size()});
}
inline result<void> volume(report_text &w, const iso9660 &fs, coverage &map, std::vector<std::string> &labels) {
    auto claim = [&](size pos, size len, std::string name) -> result<void> {
        map.claim({pos, len}, unsigned(labels.size()))??;
        labels.push_back(std::move(name));
        return {};
    };
    claim(0, 16 * 2048, "system area")??;
    for (unsigned i = 16; i < 272; ++i) {
        auto h = fs.media().logical().load<1>(size(i) * 2048)??;
        unsigned type = std::to_integer<unsigned>(h[0]);
        w.row("  Descriptor LBA {:>8}    type {}", i, type);
        claim(size(i) * 2048, 2048, std::format("descriptor {}", type))??;
        if (type == 255)
            break;
    }
    auto p = fs.descriptor()??;
    auto field = [&](sv name, unsigned at, unsigned length) {
        auto v = text_view(p).substr(at, length);
        while (!v.empty() && (!v.back() || v.back() == ' '))
            v.remove_suffix(1);
        w.row("  {:<22} {}", name, v.empty() ? "(blank)" : escaped(v));
    };
    field("System", 8, 32);
    field("Volume", 40, 32);
    field("Volume set", 190, 128);
    field("Publisher", 318, 128);
    field("Preparer", 446, 128);
    field("Application", 574, 128);
    for (unsigned i = 0; i < 4; ++i) {
        unsigned at = 813 + 17 * i;
        field(std::array{"Created", "Modified", "Expires", "Effective"}[i], at, 16);
        w.row("  UTC offset (minutes)   {}", 15 * std::to_integer<signed char>(p[at + 16]));
    }
    w.row("  Declared volume        {} bytes", decimal(fs.volume_bytes()));
    cursor c(bytes(p).subspan(132));
    auto len = c.dual<unsigned>()??;
    for (unsigned i = 0; i < 4; ++i) {
        auto lba = (i < 2 ? c.read_le<unsigned>() : c.read_be<unsigned>())??;
        if (!lba)
            continue;
        auto name = std::format("path table {}{}", i < 2 ? 'L' : 'M', 1 + i % 2);
        w.row("  {:<22} LBA {}   {} bytes", name, lba, len);
        claim(size(lba) * 2048, len, name)??;
        if (len % 2048)
            claim(size(lba) * 2048 + len, 2048 - len % 2048, name + " padding")??;
    }
    auto checked = verify_path_tables(fs)??;
    w.row("  Verified copies        {}", checked);
    return {};
}
inline result<void> executable(report_text &w, const source &src) {
    auto e = elf32::open(src)??;
    auto h = e.info();
    w.row("  ELF32 MIPS little-endian   entry {:#010x}   type {}   flags {:#x}   version {}   header {} bytes",
          h.entry, h.type, h.flags, h.version, h.ehsize);
    w.row("  Program table {:#x} x {}   Section table {:#x} x {}   Name section {}", h.phoff, h.phnum, h.shoff,
          h.shnum, h.names);
    w.line(
        "  SEG   TYPE       FILE        VIRTUAL     PHYSICAL       STORED       MEMORY     ZERO FILL   FLAGS    ALIGN");
    unsigned i = 0;
    for (auto s : e.program_headers())
        w.row("  {:3}  {:08X}   {:08X}    {:08X}    {:08X}   {:10}   {:10}    {:10}   {:05X}  {}", i++, s.type,
              s.file, s.address, s.physical, s.stored, s.memory, std::saturating_sub(s.memory, s.stored),
              s.flags, s.alignment);
    w.line("  SEC   TYPE        FILE        VIRTUAL           SIZE    FLAGS    LINK    ALIGN   NAME");
    i = 0;
    for (auto s : e.section_headers()) {
        w.row("  {:3}   {:08X}    {:08X}    {:08X}    {:10}   {:06X}    {:4}   {:6}   {}{}", i, s.type, s.file,
              s.address, s.length, s.flags, s.link, s.alignment, escaped(e.section_name(i).value_or("")),
              s.type == 8 ? " [memory only]" : "");
        ++i;
    }
    unsigned total = 0, assets = 0;
    for (i = 0; i < h.shnum; ++i) {
        auto s = e.section_headers()[i];
        if (s.type != 2 && s.type != 11)
            continue;
        w.row("  Symbol table {}   {} entries   * marks possible asset-related symbols", i, s.length / 16);
        w.line("    SLOT      VALUE         SIZE   BIND  TYPE    SEC     NAME");
        for (unsigned j = 0; j < s.length / 16; ++j) {
            auto sym = e.read_symbol(i, j);
            auto name = e.symbol_name(i, j);
            if (!sym || !name) {
                w.issue(!sym ? sym.error() : name.error());
                continue;
            }
            auto upper = *name;
            for (auto &ch : upper)
                ch = hoshino::ascii::upper(ch);
            bool asset = false;
            for (auto term : {"RESOURCE", "RSID", "TEXTURE", "SOUND", "MUSIC", "LEVEL", "GRID", "FONT", "STAGE"})
                asset |= upper.contains(term);
            assets += asset;
            ++total;
            w.row("  {:6}   {:08X}   {:10}   {:4}  {:4}  {:5}   {} {}", j, sym->value, sym->length, sym->info >> 4,
                  sym->info & 15, sym->section, asset ? '*' : ' ', escaped(*name));
        }
    }
    w.row("  {} sections   {} symbols read   {} asset-related candidates", h.shnum, decimal(total), assets);
    return {};
}
inline result<void> boot(report_text &w, const iso9660 &fs) {
    auto id = fs.find("SYSTEM.CNF");
    if (!id && id.error().code == error_code::not_found) {
        w.line("  SYSTEM.CNF absent");
        return {};
    }
    auto cfg = system_cnf::parse(fs.open(id??)??)??;
    w.row("  BOOT2 = {}    BOOT = {}    VER = {}    VMODE = {}", escaped(cfg.boot()), escaped(cfg.legacy_boot()),
          escaped(cfg.version()), escaped(cfg.video_mode()));
    for (auto &[k, v] : cfg.unknown())
        w.row("  {} = {}", escaped(k), escaped(v));
    auto target = cfg.validate(fs)??;
    w.row("  Verified boot file ID {}", target.slot);
    return {};
}
}
inline result<std::string> inspect_asset(const source &s, buffer scratch) {
    if (s.length() < 4)
        return std::string("unknown");
    auto sig = s.load<4>()??;
    if (text_view(sig) == "TIM2") {
        auto t = tim2::open(s)??;
        auto p = t.picture(0)??;
        return std::format("TIM2  {} pictures  {}x{}", t.count(), p.info().width, p.info().height);
    }
    if (text_view(sig) == "VAGp") {
        auto a = vag::open(s)??;
        auto m = a.markers(scratch)??;
        return std::format("VAGp  {} Hz  {} frames  {}", a.sample_rate(), a.frame_count(),
                           m ? std::format("loop {}..{}", m->start, m->end) : "no loop");
    }
    if (text_view(sig) == "\177ELF") {
        auto e = elf32::open(s)??;
        return std::format("ELF32 MIPS  entry {:#x}", e.entry_point());
    }
    return std::string("unknown");
}
inline result<bool> same_content(const source &a, const source &b, buffer scratch) {
    if (a.length() != b.length())
        return false;
    if (scratch.size() < 2)
        return fail(error_code::insufficient_buffer, operation::read);
    for (size pos = 0; pos < a.length();) {
        auto n = std::min<size>(a.length() - pos, scratch.size() / 2);
        a.read_exact(pos, scratch.first(n))??;
        b.read_exact(pos, scratch.subspan(n, n))??;
        if (std::memcmp(scratch.data(), scratch.data() + n, n))
            return false;
        pos += n;
    }
    return true;
}
namespace atlas {
inline std::string pathname(const iso9660 &fs, unsigned i, bool normalized = false) {
    std::string out;
    while (i) {
        auto n = fs.name(i);
        auto name = escaped(n);
        if (normalized) {
            name = escaped(detail::stem(n));
            auto version = n.find(';');
            if (version != sv::npos)
                name += escaped(n.substr(version));
        }
        out = "/" + name + out;
        i = fs.records()[i].parent;
    }
    return out.empty() ? "/" : out;
}
inline result<void> generate(report_text &w, const path &input, const source &guard, const iso9660 &fs,
                             const report_extension &extension) {
    auto &d = fs.media();
    auto t = d.describe();
    auto rows = fs.records();
    bool quick = w.options.quick;
    w.line(std::string(132, '='));
    w.row("  DISC INVENTORY    {}    |    {}    |    ISO 9660", filename(input), quick ? "QUICK" : "FULL");
    w.line(std::string(132, '='));
    if (quick)
        w.line("  Skipped: whole-image verification, hashes, asset scans and decompression.");
    w.line("  01 Overview           02 Track geometry     03 Volume and path tables       04 Directory tree");
    w.line(
        "  05 File inventory     06 Storage map        07 Boot configuration           08 Executables and symbols");
    w.line("  09 Archives           10 Groups             11 Asset classifications        12 Names and evidence");
    w.line("  13 Unknown regions    14 Checksums          15 Validation and coverage");
    if (extension && !quick)
        w.line(
            "  Find a name or ID with Ctrl+F. Search RECOVERED NAME INDEX for embedded names and CONFIRMED ROLE for references.");
    w.heading(1, "DISC OVERVIEW");
    w.row("  Volume       {}    |    {} records including root",
          fs.label().empty() ? "(blank)" : escaped(fs.label()), rows.size());
    w.row("  Physical     {} bytes ({:.2f} MiB)    Logical  {} bytes ({:.2f} MiB)", decimal(d.physical().length()),
          double(d.physical().length()) / 1048576, decimal(d.logical().length()),
          double(d.logical().length()) / 1048576);
    w.heading(2, "TRACK AND SECTOR GEOMETRY");
    {
        auto ext = input.extension().wstring();
        for (auto &c : ext)
            if (c >= L'a' && c <= L'z')
                c -= 32;
        if (ext == L".CUE") {
            auto b = guard.materialize(limits{}.cue_bytes)??;
            auto c = cue::parse(text_view(b))??;
            w.row("  Backing file   {}   INDEX 00 {}   INDEX 01 {}   stored gap {}   synthetic pregap {} frames",
                  escaped(c.filename), c.has_zero ? std::to_string(c.index - c.stored_gap) : "absent", c.index,
                  c.stored_gap, c.pregap);
        }
    }
    w.row("  Track 01   {}   {} sectors   stride {}   header {}   payload 2048   trailer {}",
          t.mode == layout::mode2   ? "MODE2/2352 Form 1"
          : t.mode == layout::mode1 ? "MODE1/2352"
                                    : "cooked/2048",
          decimal(t.sectors), t.stride, t.payload, t.stride - t.payload - 2048);
    w.row("  Physical byte = ({} + logical / 2048) * {} + {} + logical % 2048    (integer division)", t.first,
          t.stride, t.payload);
    w.row("  Prefix {} bytes   headers {} bytes   trailers {} bytes   physical range [0, {:#x})",
          decimal(t.first * t.stride), decimal(t.sectors * t.payload),
          decimal(t.sectors * (t.stride - 2048 - t.payload)), d.physical().length());
    w.heading(3, "VOLUME DESCRIPTORS AND PATH TABLES");
    coverage map(d.logical().length());
    std::vector<std::string> labels;
    w.check(volume(w, fs, map, labels));
    std::vector<unsigned> order;
    auto walk = [&](this auto &&self, unsigned i) -> void {
        order.push_back(i);
        auto r = rows[i];
        std::vector<unsigned> children;
        for (unsigned j = 0; j < r.children; ++j)
            children.push_back(r.first_child + j);
        std::ranges::sort(children, [&](unsigned a, unsigned b) {
            return fs.name(a) == fs.name(b) ? a < b : fs.name(a) < fs.name(b);
        });
        for (auto j : children)
            self(j);
    };
    walk(0);
    w.heading(4, "DIRECTORY TREE   |   ORIGINAL ISO NAMES");
    std::map<std::string, std::pair<unsigned, size>> extensions;
    std::array<unsigned, 5> bins{};
    unsigned files = 0;
    for (auto i : order) {
        auto r = rows[i];
        w.row("  {:6}  {}{}{}{}", i, std::string(2 * r.depth, ' '), i ? "+-- " : "", escaped(fs.name(i)),
              r.directory() ? "/" : "");
        if (r.directory())
            continue;
        ++files;
        auto stem = detail::stem(fs.name(i));
        auto dot = stem.rfind('.');
        auto &group = extensions[dot == sv::npos ? "(none)" : escaped(stem.substr(dot + 1))];
        ++group.first;
        group.second += r.length;
        ++bins[!r.length ? 0 : r.length < 1024 ? 1 : r.length < (1 << 20) ? 2 : r.length < (16 << 20) ? 3 : 4];
    }
    w.row("  {} files   {} directories including root", files, rows.size() - files);
    w.row("  Empty {}    <1 KiB {}    1 KiB..<1 MiB {}    1..<16 MiB {}    >=16 MiB {}", bins[0], bins[1], bins[2],
          bins[3], bins[4]);
    for (auto &[ext, g] : extensions)
        w.row("  {:>8} files   {:>18} bytes   {}", g.first, decimal(g.second), ext);
    w.heading(5, "FILE INVENTORY   |   OFFSETS IN HEX, ENDPOINTS INCLUSIVE");
    w.line("  ID       KIND   FLAGS ATTR    LOGICAL BYTES   EXTENTS   ORIGINAL PATH");
    auto physical = [&](size p) { return (t.first + p / 2048) * t.stride + t.payload + p % 2048; };
    for (auto i : order) {
        auto r = rows[i];
        w.row("  {:6}   {:4}   {:02X}   {:3}   {:>16}   {:7}   {}", i, r.directory() ? "DIR" : "FILE", r.flags,
              r.attributes, decimal(r.length), r.extent_count, pathname(fs, i));
        w.row("           Lookup  {}", pathname(fs, i, true));
        auto parts = fs.extents(fs.id(i))??;
        unsigned k = 0;
        for (auto part : parts) {
            ++k;
            if (k == 1 && r.attributes) {
                const auto attr_bytes = size(r.attributes) * block_size;
                map.claim({part.begin - attr_bytes, attr_bytes}, unsigned(labels.size()))??;
                labels.push_back(std::format("extended attributes {}", i));
            }
            if (!part.length) {
                w.row("           Empty extent at {:#x}", part.begin);
                continue;
            }
            auto end = part.begin + part.length - 1;
            auto padding = 2047 - end % 2048;
            w.row("           #{:<3} LBA {}..{}  logical {:#x}..{:#x}  physical payload {:#x}..{:#x}  pad {}", k,
                  part.begin / 2048, end / 2048, part.begin, end, physical(part.begin), physical(end), padding);
            auto claim = [&](byte_range b, sv role) -> result<void> {
                map.claim(b, unsigned(labels.size()))??;
                labels.push_back(std::format("{} {}.{}", role, i, k));
                return {};
            };
            claim(part, r.directory() ? "directory" : "file")??;
            if (padding)
                claim({end + 1, padding}, "padding")??;
        }
    }
    w.heading(6, "STORAGE MAP   |   HALF-OPEN LOGICAL RANGES, TRACK-RELATIVE LBAs");
    w.line("  BEGIN          END                BYTES        LBA RANGE           OWNERS (record.extent)");
    std::vector<byte_range> gaps;
    auto counts = map.visit([&](byte_range r, const auto &owners) {
        if (owners.empty())
            gaps.push_back(r);
        w.row("  {:012X}   {:012X}   {:>14}    {:>8}..{:<8}   {}", r.begin, r.begin + r.length, decimal(r.length),
              r.begin / 2048, (r.begin + r.length - 1) / 2048,
              owners.empty()      ? "unreferenced"
              : owners.size() > 1 ? "SHARED / OVERLAP"
                                  : labels[*owners.begin()]);
        if (owners.size() > 1)
            for (auto j : owners)
                w.row("                                                                    {}", labels[j]);
    });
    w.heading(7, "BOOT CONFIGURATION");
    w.check(boot(w, fs));
    w.heading(8, "EXECUTABLES AND SYMBOLS");
    if (!quick)
        for (auto i : order)
            if (!rows[i].directory() && rows[i].length >= 4) {
                auto s = fs.open(fs.id(i))??;
                auto sig = s.load<4>();
                if (!sig) {
                    w.issue(sig.error());
                    continue;
                }
                if (text_view(*sig) == "\177ELF") {
                    w.line(pathname(fs, i));
                    w.check(executable(w, s));
                }
            }
    if (quick)
        w.line("  Skipped");
    if (extension)
        w.check((*extension)(w, fs));
    else {
        w.heading(9, "ARCHIVES");
        w.line("  Opaque file payloads. No title-specific reader selected.");
        w.heading(10, "RESOURCE GROUPS");
        w.line("  Not inspected");
    }
    w.heading(11, "ISO ASSET CLASSIFICATIONS");
    for (auto i : order)
        if (!rows[i].directory()) {
            auto s = fs.open(fs.id(i))??;
            w.row("  {:6}  {}", i, pathname(fs, i));
            if (quick)
                continue;
            auto type = inspect_asset(s, w.scratch);
            if (type)
                w.row("          {}", detail::iso_match("SYSTEM.CNF", fs.name(i)) ? "boot configuration" : *type);
            else if (type.error().code == error_code::unsupported_feature ||
                     type.error().code == error_code::unsupported_format)
                w.line("          unsupported profile");
            else
                w.issue(type.error());
        }
    w.heading(12, "NAMES AND EVIDENCE");
    w.line(
        "  ORIGINAL = ISO directory record (04). Archive evidence, when available, appears beside the relevant entries in 09 and 10.");
    w.heading(13, "UNREFERENCED LOGICAL REGIONS   |   CONTENT OR PURPOSE UNKNOWN");
    if (gaps.empty())
        w.line("  None");
    for (auto g : gaps)
        w.row("  [{:#x}, {:#x})   {} bytes", g.begin, g.begin + g.length, decimal(g.length));
    w.heading(14, "CHECKSUMS   |   XXH3-128");
    if (!quick) {
        auto hash = [&](const source &s, sv name) -> result<void> {
            auto value = xxh128(s, w.scratch)??;
            w.row("  {}    {}", hex(value), name);
            return {};
        };
        w.check(hash(d.physical(), "physical image"));
        w.check(hash(d.logical(), "logical image"));
        auto fp = fingerprint(d, fs);
        if (fp)
            w.row("  {}    metadata sample v{}   mask {:#x}", hex(fp->digest), fp->format_version, fp->components);
        else
            w.issue(fp.error());
        std::map<std::tuple<size, size, size>, std::vector<unsigned>> seen;
        for (auto i : order)
            if (!rows[i].directory()) {
                auto s = fs.open(fs.id(i))??;
                auto h = xxh128(s, w.scratch);
                if (!h) {
                    w.issue(h.error());
                    continue;
                }
                w.row("  {}    {}", hex(*h), pathname(fs, i));
                auto &bucket = seen[{s.length(), h->hi, h->lo}];
                bool duplicate = false;
                for (auto j : bucket) {
                    auto other = fs.open(fs.id(j))??;
                    if (same_content(s, other, w.scratch)??) {
                        auto a = fs.extents(fs.id(i))??;
                        auto b = fs.extents(fs.id(j))??;
                        bool shared = std::ranges::equal(
                            a, b, [](auto x, auto y) { return x.begin == y.begin && x.length == y.length; });
                        w.row("      Exact duplicate of ID {}  ({})", j,
                              shared ? "same extents" : "different extents");
                        duplicate = true;
                        break;
                    }
                }
                if (!duplicate)
                    bucket.push_back(i);
            }
    } else
        w.line("  Skipped");
    w.heading(15, "VALIDATION AND COVERAGE");
    size logical = counts.owned + counts.shared + counts.unknown;
    size physical_total = logical + t.first * t.stride + t.sectors * (t.stride - 2048);
    w.row("  Single owner {}   Shared {}   Unreferenced {}   Logical {}   Physical {}", decimal(counts.owned),
          decimal(counts.shared), decimal(counts.unknown), decimal(logical), decimal(physical_total));
    if (logical != d.logical().length() || physical_total != d.physical().length())
        return fail(error_code::inconsistent_metadata, operation::volume);
    if (!quick)
        w.row("  Verification requested for {} sectors and {} files. See individual diagnostics above.",
              decimal(t.sectors), files);
    w.line(
        "  Reconciled byte totals include unknown regions. Coverage does not establish the purpose of unknown bytes.");
    return {};
}
}
inline result<void> disc_report(const path &input, const path &output, report_options options = {},
                                report_extension extension = {}) {
    // Keep both CUE and backing file open without delete sharing throughout replacement.
    auto guard = open_file(input)??;
    auto d = disc::open(input)??;
    auto fs = iso9660::mount(d)??;
    bool partial = false;
    auto emit = [&](const writer &sink) -> result<void> {
        report_text w(sink, options);
        if (options.research && extension)
            w.check((*extension)(w, fs));
        else
            w.check(atlas::generate(w, input, guard, fs, extension));
        partial = w.issues != 0;
        w.row("  STATUS   {}    |    {} issues    |    {}", partial ? "PARTIAL" : "COMPLETE", w.issues,
              options.quick      ? "metadata only"
              : options.research ? "name research"
                                 : "full");
        return w.finish();
    };
    norma::publish_file(output, options.overwrite, emit)??;
    if (partial)
        return fail(error_code::inconsistent_metadata, operation::volume);
    return {};
}
inline result<void> report_command(std::span<const std::string> args, report_extension extension = {}) {
    auto bad = fail(error_code::invalid_argument, operation::open);
    if (args.size() < 3)
        return bad;
    report_options opt{};
    opt.research = args[0] == "research";
    if ((opt.research && !extension) || (!opt.research && args[0] != "report"))
        return bad;
    struct flags {
        [[=hoshino::cli::flag{"--quick"}]] bool quick{};
        [[=hoshino::cli::flag{"--overwrite"}]] bool overwrite{};
        [[=hoshino::cli::flag{"--output"}]] std::string_view output{};
    };
    auto parsed = hoshino::cli::parse<flags>(args.subspan(2), hoshino::cli::read_value{}, true);
    if (!parsed || (opt.research && parsed->quick) || parsed->output.empty()) return bad;
    opt.quick = parsed->quick;
    opt.overwrite = parsed->overwrite;
    path output = file_path(parsed->output);
    if (output.empty())
        return bad;
    return disc_report(file_path(args[1]),
                       output, opt, extension);
}
}
