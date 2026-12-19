export module mojo.catalog;
import std;
import hoshino;
import norma.report;
import mojo.rez;

export namespace mojo::catalog {
using namespace norma;
using sv = std::string_view;
using rez::record;
struct evidence {
    bool reviewed{};
    std::map<unsigned, std::string> roles;
    std::set<unsigned> conflicts;
    void associate(unsigned id, std::string role) {
        if (conflicts.contains(id))
            return;
        auto [it, added] = roles.try_emplace(id, role);
        if (!added && it->second != role) {
            conflicts.insert(id);
            roles.erase(it);
        }
    }
};
using rez::revision;
// Only named, file-backed ID arrays reviewed against this pair of binaries.
struct binding {
    sv symbol, role;
    unsigned address, count, type;
};
inline constexpr binding reviewed_tables[] = {{"worldRSIDs", "world group", 0x28c130, 12, 19},
                                              {"envRSIDs", "environment group", 0x28c160, 12, 19},
                                              {"musicRSIDs", "music", 0x28c190, 12, 29},
                                              {"demoControlRSID", "demo control", 0x28ab60, 3, 1}};
inline result<void> research(report_text &w, const iso9660 &fs, const rez::directory &dir, evidence &ev) {
    auto cfg =
        system_cnf::parse(fs.open(fs.find("SYSTEM.CNF")??)??)??;
    auto executable = fs.open(cfg.validate(fs)??)??;
    auto elf = elf32::open(executable)??;
    auto eh = hex(xxh128(executable, w.scratch)??);
    auto ah = hex(xxh128(dir.input, w.scratch)??);
    ev.reviewed = revision(eh, ah);
    w.row("  Executable XXH3-128 {}    RESOURCE.REZ XXH3-128 {}", eh, ah);
    if (!ev.reviewed)
        w.line("  REVISION MISMATCH   Reviewed roles and inferences suppressed.");
    w.line("  ORIGINAL = ISO name    RECOVERED = literal ID mapping    CONFIRMED ROLE = reviewed symbol reference");
    w.line(
        "  INFERRED = tentative purpose    UNKNOWN = no supported association    RESOURCE_* = generated identifier");
    w.line("  The REZ record contains no filename field. Embedded names are indexed after the group inventory.");
    if (w.options.research) {
        w.line("  Source files");
        for (unsigned i = 1; i < fs.records().size(); ++i)
            w.row("    ORIGINAL  {}", atlas::pathname(fs, i));
        w.row("  ELF entry {:#x}   See section 08 in the full report for the complete symbol table.",
              elf.entry_point());
        w.line("  File-backed string leads   |   unassigned strings cannot identify a resource");
        // Only scan stored loadable data. Keep a line-bounded candidate across I/O blocks.
        for (auto seg : elf.program_headers())
            if (seg.type == 1 && seg.stored) {
                auto part = executable.subrange({seg.file, seg.stored})??;
                std::string word;
                size pos = seg.file;
                bool overflow = false;
                auto collect = [&](bytes block) -> result<void> {
                    for (auto b : block) {
                        auto ch = std::to_integer<unsigned>(b);
                        if (ch >= 32 && ch < 127) {
                            if (word.size() < limits{}.line_bytes)
                                word += char(ch);
                            else
                                overflow = true;
                        } else {
                            if (!overflow && !ch && word.size() >= 4) {
                                auto upper = word;
                                for (auto &v : upper)
                                    v = hoshino::ascii::upper(v);
                                bool hit = false;
                                for (auto term :
                                     {"RESOURCE", "MUSIC", "STAGE", "WORLD", "TEXTURE", ".REZ", ".VAG", ".TM2",
                                      ".WAV", ".TGA", ".BMP", ".IRX", ".ISO", ".IMG", ".ICO", ".SYS"})
                                    hit |= upper.contains(term);
                                if (hit)
                                    w.row("    LEAD   file {:#010x}   {}", pos - word.size(), escaped(word));
                            }
                            word.clear();
                            overflow = false;
                        }
                        ++pos;
                    }
                    return {};
                };
                part.stream(w.scratch, collect)??;
            }
    }
    w.line("  ID references   |   executable virtual address and archive type");
    unsigned si = 0;
    for (auto sec : elf.section_headers()) {
        unsigned index = si++;
        if (sec.type != 2 && sec.type != 11)
            continue;
        for (unsigned j = 0; j < sec.length / 16; ++j) {
            auto name = elf.symbol_name(index, j)??;
            if (!name.contains("RSID"))
                continue;
            auto sym = elf.read_symbol(index, j)??;
            auto at = elf.file_offset(sym.value);
            if (w.options.research)
                w.row("    SYMBOL   {:#010x}  {:6} bytes  {:<15} {}", sym.value, sym.length,
                      at ? "file-backed" : "unmapped", escaped(name));
            if (!ev.reviewed || !at)
                continue;
            for (auto b : reviewed_tables) {
                if (name != b.symbol || sym.value != b.address || sym.length != 4 * b.count || (sym.info & 15) != 1)
                    continue;
                for (unsigned i = 0; i < b.count; ++i) {
                    auto data = executable.load<4>(*at + 4 * i)??;
                    auto id = cursor(data).read_le<unsigned>()??;
                    if (id < dir.first || id - dir.first >= dir.slots.size() ||
                        dir.slots[id - dir.first].type != b.type ||
                        !dir.slots[id - dir.first].range().fits(dir.table) || !dir.slots[id - dir.first].stored) {
                        w.row("    CONFLICT   {}[{}] -> {}", name, i, id);
                        ev.conflicts.insert(id);
                        ev.roles.erase(id);
                        continue;
                    }
                    auto role = std::format("{}   {}[{}] at {:#010x}", b.role, name, i, sym.value + 4 * i);
                    ev.associate(id, role);
                }
            }
        }
    }
    for (auto &[id, role] : ev.roles)
        w.row("    CONFIRMED ROLE   {:5}  type {:3}   {}", id, dir.slots[id - dir.first].type, role);
    for (auto id : ev.conflicts)
        w.row("    CONFLICT   {}   withheld", id);
    w.row("  {} reviewed associations   {} conflicts   0 direct filename mappings in ELF tables", ev.roles.size(),
          ev.conflicts.size());
    if (ev.reviewed) {
        w.line("  INFERRED   type 42 / child 6: object data (LoadLevelObjects 0x2411B0)");
        w.line("  INFERRED   type 43 / child 7: grid data (LoadGridResource 0x241A90)");
        w.line(
            "  These clues do not establish campaign order. Runtime-only stageRSID has no reviewed static mapping.");
    }
    return {};
}

// This title ships a zero-length RESET and a ROMDIR at offset zero. Require the three
// structural records before treating the remaining names as directory entries.
inline result<void> iop_directory(report_text &w, const source &img) {
    auto header = img.load<48>()??;
    if (!text_view(header).starts_with(sv("RESET\0", 6)) || text_view(header).substr(16, 7) != sv("ROMDIR\0", 7) ||
        text_view(header).substr(32, 8) != sv("EXTINFO\0", 8))
        return fail(error_code::unsupported_format, operation::archive);
    auto length = cursor(bytes(header).subspan(28)).read_le<unsigned>()??;
    auto extra = cursor(bytes(header).subspan(44)).read_le<unsigned>()??;
    if (length < 64 || length % 16 || length / 16 > limits{}.archive_records || size(length) + extra > img.length())
        return fail(error_code::invalid_header, operation::archive);
    auto table = img.subrange({0, length})??;
    auto rows = table.materialize(limits{}.metadata)??;
    size offset = 0, ext = length;
    w.line("  IOP image ROMDIR   |   ORIGINAL names, offsets within image, EXTINFO descriptions");
    w.line("    NAME            OFFSET       BYTES     XXH3-128                            DESCRIPTION");
    for (unsigned i = 0; i < length; i += 16) {
        cursor c(bytes(rows).subspan(i, 16));
        auto name = c.fixed(10, char{})??;
        auto n = c.read_le<std::uint16_t>()??;
        auto stored = c.read_le<unsigned>()??;
        if (name.empty()) {
            if (i + 16 != length || ext != size(length) + extra || n || stored)
                return fail(error_code::invalid_record, operation::archive, i);
            w.row("    {} original names   {} bytes including alignment before final file   {} trailing bytes",
                  i / 16, decimal(offset), decimal(img.length() - offset));
            return {};
        }
        if (!byte_range{ext, n}.fits(size(length) + extra) || (i == 0 && stored))
            return fail(error_code::invalid_extent, operation::archive, ext);
        auto file = img.subrange({offset, stored})??;
        auto info = img.subrange({ext, n})??;
        auto data = info.materialize(65535)??;
        cursor meta(data);
        std::string description;
        while (meta.remaining()) {
            meta.advance(2)??;
            auto len = meta.read_le<std::uint8_t>()??;
            auto kind = meta.read_le<std::uint8_t>()??;
            auto value = meta.fixed(len, char{})??;
            if (kind == 3 && i >= 48)
                description = escaped(value);
        }
        std::string hash = "skipped";
        if (!w.options.quick)
            hash = hex(xxh128(file, w.scratch)??);
        w.row("    {:<10}   {:>10}   {:>10}     {:<32}    {}", escaped(name), decimal(offset), decimal(stored),
              hash, description);
        ext += n;
        offset += size(stored);
        if (i + 32 < length)
            offset = (offset + 15) / 16 * 16;
    }
    return fail(error_code::invalid_record, operation::archive, length);
}
inline result<std::string> embedded_name(const source &s, unsigned type, bool reviewed) {
    if (type == 42 && reviewed && s.length() >= 64) {
        auto bytes = s.load<64>()??;
        auto text = text_view(bytes);
        auto end = text.find(char{});
        if (end < 64 && text.substr(0, end).ends_with(".max"))
            return "source filename at +0x00   " + escaped(text.substr(0, end));
    }
    if (type == 1 && s.length() >= 4) {
        auto sig = s.load<4>()??;
        if (text_view(sig) == "\177ELF") {
            auto elf = elf32::open(s)??;
            auto id = elf.find_section(".iopmod");
            if (id) {
                auto sec = elf.section_headers()[*id];
                if (sec.type != 0x70000080 || sec.length <= 26)
                    return fail(error_code::invalid_record, operation::elf, sec.file);
                auto field = s.subrange({size(sec.file) + 26, sec.length - 26})??;
                auto raw = field.materialize(limits{}.line_bytes)??;
                auto name = cursor(raw).terminated(raw.size())??;
                if (!name.empty())
                    return "module .iopmod+0x1a   " + escaped(name);
            }
        }
    }
    return std::string{};
}
struct copy {
    record r;
    std::string label;
    bool decoded;
};
struct inventory {
    report_text &w;
    const rez::directory &dir;
    evidence &ev;
    rez::workspace current, compare;
    std::map<std::tuple<size, size, size>, std::vector<copy>> seen;
    std::map<unsigned, unsigned> types;
    std::vector<std::pair<std::string, std::string>> recovered;
    unsigned remaining, groups{}, children{}, empty{}, compressed{}, validated{}, identical{}, unresolved{};
    result<void> checksum(record r, const std::string &label, source s, bool decoded) {
        auto h = xxh128(s, w.scratch)??;
        w.row("      {:<8} {}    {:>14} bytes", decoded ? "decoded" : "stored", hex(h), decimal(s.length()));
        auto &bucket = seen[{s.length(), h.hi, h.lo}];
        for (auto &entry : bucket) {
            auto other = dir.stored(entry.r)??;
            if (entry.decoded) {
                compare.unpack(other, entry.r.allocation)??;
                other = source(compare.decoded_bytes);
            }
            if (same_content(s, other, w.scratch)??) {
                ++identical;
                w.row("      Exact duplicate of {} {}   ({})", entry.label, entry.decoded ? "decoded" : "stored",
                      r.offset == entry.r.offset && r.stored == entry.r.stored ? "shared extent"
                                                                               : "different extents");
                return {};
            }
        }
        bucket.push_back({r, label, decoded});
        return {};
    }
    result<void> inspect(record r, const std::string &label) {
        ++types[r.type];
        if (w.options.quick || (w.options.research && r.type != 42 && r.type != 1))
            return {};
        auto src = dir.stored(r)??;
        if (!w.options.research)
            checksum(r, label, src, false)??;
        if (r.type == 19)
            return {};
        if (r.flags > 1) {
            w.line("      Unsupported flags");
            return {};
        }
        if (r.compressed()) {
            auto count = current.unpack(src, r.allocation)??;
            ++compressed;
            w.row("      declared {}   produced {}   consumed {}   padding {}   expansion {:.3f}x",
                  decimal(current.decoded_bytes.size()), decimal(count.produced), decimal(count.consumed),
                  decimal(r.stored - count.consumed), double(count.produced) / count.consumed);
            src = source(current.decoded_bytes);
            if (!w.options.research)
                checksum(r, label, src, true)??;
        }
        auto name = embedded_name(src, r.type, ev.reviewed)??;
        if (!name.empty()) {
            recovered.emplace_back(label, name);
            w.row("      RECOVERED   {}", name);
        }
        if (w.options.research)
            return {};
        auto asset = inspect_asset(src, w.scratch);
        if (asset)
            w.row("      Container  {}", *asset);
        else if (asset.error().code == error_code::unsupported_feature ||
                 asset.error().code == error_code::unsupported_format)
            w.line("      Unsupported container profile");
        else
            return std::unexpected(asset.error());
        return {};
    }
    void check(result<void> status, record r, const std::string &label) {
        if (!status) {
            auto e = status.error();
            w.row("      ! {}   REZ base {:#x}   failure offset {:#x} within operation", label, r.offset, e.at);
            w.issue(e);
        }
    }
    void describe(const std::string &key, record r, sv status) {
        w.row("  {:<27} {:>6}  {:>12}  {:>12}  {:>12}   {:04X}    {:08X} {:08X}   {}", key, r.type,
              decimal(r.offset), decimal(r.stored), decimal(r.allocation), r.flags, r.opaque_a, r.opaque_b, status);
    }
    void ranges(coverage &map, size base, const std::vector<std::string> &labels) {
        auto totals = map.visit([&](byte_range b, const auto &owners) {
            if (owners.size() == 1)
                return;
            w.row("      [{:#x},{:#x})   {}", base + b.begin, base + b.begin + b.length,
                  owners.empty() ? "unreferenced" : "overlap / alias");
            for (auto i : owners)
                w.row("          {}", labels[i]);
        });
        w.row("      Ownership bytes    single {}   shared {}   unreferenced {}", decimal(totals.owned),
              decimal(totals.shared), decimal(totals.unknown));
    }
    result<void> group(record r, const std::string &label, unsigned depth) {
        if (depth >= limits{}.depth)
            return fail(error_code::capacity_exceeded, operation::archive, r.offset);
        auto slots = dir.children(r, remaining)??;
        remaining -= unsigned(slots.size());
        ++groups;
        children += unsigned(slots.size());
        size payload = r.stored - r.flags;
        coverage map(payload);
        std::vector<std::string> labels;
        w.line();
        w.row("  GROUP {}   REZ {:#x}   stored {}   allocation {}   trailer [{:#x},{:#x})   {} slots", label,
              r.offset, decimal(r.stored), decimal(r.allocation), r.offset + payload, r.offset + size(r.stored),
              slots.size());
        w.line(
            "  GENERATED ID                  TYPE    REZ OFFSET        STORED    ALLOCATION   FLAG    OPAQUE WORDS       STATUS");
        unsigned slot = 0;
        for (auto child : slots) {
            unsigned j = slot++;
            auto key = std::format("{}_CHILD_{:03}", label, j);
            if (!child.stored) {
                ++empty;
                describe(key, child, "EMPTY");
                continue;
            }
            // Each descent excludes the parent's trailer and therefore strictly shrinks.
            if (!rez::contains(r, child)) {
                describe(key, child, "INVALID");
                w.issue(failure{error_code::invalid_extent, operation::archive, child.offset, payload, child.stored,
                                j});
                continue;
            }
            map.claim({child.offset - r.offset, child.stored}, unsigned(labels.size()))??;
            labels.push_back(key);
            describe(key, child, "BOUNDED");
            if (ev.reviewed && ((j == 6 && child.type == 42) || (j == 7 && child.type == 43)))
                w.row("      INFERRED   {}", j == 6 ? "object data" : "grid data");
            else {
                ++unresolved;
                w.line("      UNKNOWN role");
            }
            check(inspect(child, key), child, key);
            if (child.type == 19)
                check(group(child, key, depth + 1), child, key);
        }
        ranges(map, r.offset, labels);
        return {};
    }
    result<void> run() {
        unsigned zero = 0, other = 0, out = 0, candidate = 0;
        std::vector<std::string> labels;
        coverage map(dir.table);
        w.line(
            "  GENERATED ID                  TYPE    REZ OFFSET        STORED    ALLOCATION   FLAG    OPAQUE WORDS       STATUS");
        for (unsigned i = 0; i < dir.slots.size(); ++i) {
            auto r = dir.slots[i];
            unsigned id = dir.first + i;
            auto key = std::format("RESOURCE_{:04}", id);
            if (r.zero()) {
                ++zero;
                describe(key, r, "ZERO");
                continue;
            }
            if (!r.stored) {
                ++other;
                describe(key, r, "EMPTY");
                continue;
            }
            if (!r.range().fits(dir.table)) {
                ++out;
                describe(key, r, "OUT OF RANGE");
                continue;
            }
            if (!rez::supported(r)) {
                ++candidate;
                describe(key, r, "CANDIDATE");
                continue;
            }
            ++validated;
            map.claim(r.range(), unsigned(labels.size()))??;
            labels.push_back(key);
            auto role = ev.roles.find(id);
            describe(key, r, role != ev.roles.end() ? "REFERENCED" : "BOUNDED");
            if (role != ev.roles.end())
                w.row("      CONFIRMED ROLE   {}", role->second);
            else {
                ++unresolved;
                w.line("      UNKNOWN role");
            }
            check(inspect(r, key), r, key);
        }
        w.row("  Zero {}  other empty {}  out of range {}  in bounds {} ({} tentative, {} supported layout)", zero,
              other, out, candidate + validated, candidate, validated);
        w.line("  Data area excluding top-level table and footer. Tentative records are excluded from ownership.");
        ranges(map, 0, labels);
        w.heading(w.options.research ? 2 : 10, "RESOURCE GROUPS AND CHILDREN");
        for (unsigned i = 0; i < dir.slots.size(); ++i) {
            auto r = dir.slots[i];
            if (r.type != 19 || !r.stored || !rez::supported(r) || !r.range().fits(dir.table))
                continue;
            auto key = std::format("RESOURCE_{:04}", dir.first + i);
            check(group(r, key, 0), r, key);
        }
        w.line();
        w.row(
            "  Groups {}   child slots {}   empty children {}   decoded {}   duplicate views {}   unresolved roles {}",
            groups, children, empty, compressed, identical, unresolved);
        if (!w.options.quick) {
            w.line();
            w.row("  RECOVERED NAME INDEX   |   {} associations. Repeated names do not imply identical assets.",
                  recovered.size());
            for (auto &[key, name] : recovered)
                w.row("    {:<30} {}", key, name);
        }
        for (auto [type, count] : types)
            w.row("  Type {:5}    {:6} nonempty records", type, count);
        return {};
    }
};
inline result<void> render(report_text &w, const iso9660 &fs) {
    if (w.options.research) {
        w.line("  MOJO RESOURCE NAME RESEARCH   |   offline ELF evidence and targeted asset inspection");
        w.line(
            "  Search for CONFIRMED ROLE, SYMBOL, LEAD, RECOVERED NAME INDEX, or a generated ID such as RESOURCE_0102_CHILD_006.");
        w.line(
            "  Coverage: ELF symbols, string leads, reviewed ID arrays, IOP directory and embedded module / object names.");
        w.line(
            "  Research does not verify every sector or decode unrelated payloads. Use the full report for those checks.");
    }
    if (!w.options.research)
        w.heading(9, "MOJO ARCHIVES");
    else
        w.heading(1, "DIRECTORY AND EXECUTABLE EVIDENCE");
    auto img = fs.find("IOPRP271.IMG");
    if (img)
        w.check(iop_directory(w, fs.open(*img)??));
    else if (img.error().code != error_code::not_found)
        w.issue(img.error());
    w.line();
    w.line("  RESOURCE.REZ   |   offsets relative to archive start");
    auto dir = rez::directory::open(fs.open(fs.find("RESOURCE.REZ")??)??)
                   ??;
    w.row("  First ID {}   slots {}   table {:#x} ({} bytes)   footer {:#x}", dir.first, dir.slots.size(),
          dir.table, decimal(dir.slots.size() * 24), dir.input.length() - 2048);
    w.row("  Table alignment padding {} bytes", dir.input.length() - 2048 - dir.table - dir.slots.size() * 24);
    w.line("  BOUNDED denotes supported layout and extent only. Unused slots can contain arbitrary data.");
    w.line("  ZERO checks the first five fields. CANDIDATE denotes an unsupported or ambiguous in-bounds record.");
    evidence ev;
    if (!w.options.quick)
        w.check(research(w, fs, dir, ev));
    else
        w.line("  Reviewed associations skipped. No revision check in quick mode.");
    inventory inv{w, dir, ev};
    inv.remaining = limits{}.archive_records - unsigned(dir.slots.size());
    return inv.run();
}
}
