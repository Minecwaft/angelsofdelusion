export module mojo.exporter;
import std;
import norma.report;
import mojo.assets;
import mojo.png;
import mojo.catalog;

export namespace mojo::tools {
using namespace norma;
using namespace assets;
using sv = std::string_view;
inline std::string key(ResourceId id) {
    auto s = std::format("RESOURCE_{:04}", id.group);
    if (id.child != ~0u)
        s += std::format("_CHILD_{:03}", id.child);
    return s;
}
inline result<void> save(const path &p, bool overwrite, bytes b) {
    norma::publish_file(p, overwrite, [&](const writer &write) { return write(b); })??;
    return {};
}
inline result<void> directory(const path &p) {
    std::error_code ec;
    std::filesystem::create_directories(p, ec);
    if (ec)
        return fail(error_code::io_failure, operation::write);
    return {};
}
inline result<std::string> hash(bytes b, report_text &w) {
    return hex(xxh128(source(b), w.scratch)??);
}

// Independent check of the reviewed SetupStageArray. Track only the integer
// data flow to its 228 stores. The stack save/restore pair has no data inputs.
inline result<void> replay(const source &executable) {
    auto elf = executable.materialize(2 << 20)??;
    auto word = [&](unsigned address) -> result<unsigned> {
        if (address < 0x200000 || address % 4)
            return fail(error_code::invalid_extent, operation::elf, address);
        cursor c(elf);
        c.seek(address - 0x200000 + 256ull)??;
        return c.read_le<unsigned>();
    };
    for (unsigned i = 0; i < 12; ++i) {
        if ((word(0x28c130 + 4 * i)??) != worlds[i] ||
            (word(0x28c160 + 4 * i)??) != worlds[i] + 1)
            return fail(error_code::inconsistent_metadata, operation::elf, i);
    }
    unsigned r[32]{}, pc = 0x23e850, branch = 0;
    std::bitset<228> writes;
    for (unsigned step = 0; step < 10000; ++step) {
        auto bad = fail(error_code::inconsistent_metadata, operation::elf, pc);
        unsigned v = word(pc)??, op = v >> 26, s = v >> 21 & 31, t = v >> 16 & 31, d = v >> 11 & 31,
                 f = v & 63;
        unsigned m = unsigned(int(std::int16_t(v))), address = r[s] + m;
        unsigned next = branch ? branch : pc + 4;
        branch = 0;
        if (op == 9)
            r[t] = address;
        else if (op == 15)
            r[t] = m << 16;
        else if (op == 10 || op == 11)
            r[t] = r[s] < m;
        else if (op == 35)
            r[t] = word(address)??;
        else if (op == 43) {
            unsigned index = (address - 0x29bcf4) / 4;
            if (address % 4 || index >= 228 || writes[index] || r[t] != setup_group(index / 19, index % 19 + 1))
                return bad;
            writes.set(index);
        } else if (!op && (f == 33 || f == 45))
            r[d] = r[s] + r[t];
        else if (!op && !f)
            r[d] = r[t] << ((v >> 6) & 31);
        else if (!op && f == 8) {
            if (s == 31) {
                if (!writes.all())
                    return bad;
                return {};
            }
            branch = r[s];
        } else if (op == 4 || op == 5) {
            if ((r[s] == r[t]) == (op == 4))
                branch = pc + 4 + m * 4;
        } else if (op != 55 && op != 63)
            return bad;
        r[0] = 0;
        pc = next;
    }
    return fail(error_code::capacity_exceeded, operation::elf, pc);
}
inline result<void> stages(DiscAssetSource &src, report_text &w) {
    replay(src.reviewed()??)??;
    w.line("SetupStageArray 0x23e850   VERIFIED OFFLINE   228 stores   setup slots only, see first-stage-evidence.md for observed selections");
    w.line(" SLOT  WORLD  STAGE   WORLD ID   ENV ID   STAGE ID   GRID LAYERS   OBJECT SETS   SOURCE LEAD");
    for (unsigned world = 0; world < 12; ++world) {
        if ((src.lookup(worlds[world])??).type != 19 ||
            (src.lookup(worlds[world] + 1)??).type != 19)
            return fail(error_code::invalid_record, operation::archive, world);
    }
    for (unsigned i = 0; i < 228; ++i) {
        unsigned world = i / 19, n = i % 19 + 1, id = setup_group(world, n);
        std::string grid = "-", objects = "-", name;
        if (id) {
            auto arena = src.load(std::span(&id, 1))??;
            auto g =
                Grid::parse(arena.view(arena.find({id, 7})??)??)??;
            grid = std::to_string(g.layers.size());
            if (auto h = arena.find({id, 6})) {
                auto o = Objects::parse(arena.view(*h)??)??;
                objects = std::to_string(o.sets.size());
                name = o.source_suffix;
            }
        }
        w.row("{:5} {:6} {:6} {:10} {:8} {:10} {:13} {:13}   {}", i + 1, world, n, worlds[world], worlds[world] + 1,
              id, grid, objects, name);
    }
    return {};
}
inline result<void> describe(report_text &w, unsigned type, bytes b, bool verbose) {
    if (type == 43) {
        auto grid = Grid::parse(b)??;
        w.row("    Grid  layers {}   opaque tail records {}", grid.layers.size(), grid.tail.size() / 216);
        for (auto &l : grid.layers) {
            w.row("    {} x {}  plane stride {}  five planes (row order inferred)", l.width, l.height, l.stride);
            if (!verbose)
                continue;
            for (unsigned p = 0; p < 5; ++p) {
                w.row("    Plane {}   hex cells", p);
                for (unsigned y = 0; y < l.height; ++y) {
                    std::string row;
                    for (unsigned x = 0; x < l.width; ++x)
                        row += std::format("{:02x} ", l.cell(p, x, y)??);
                    w.line(row);
                }
            }
        }
    } else if (type == 42) {
        auto o = Objects::parse(b)??;
        w.row("    Objects  {} sets   {}   {}", o.sets.size(), o.file, o.source_suffix);
        for (auto &set : o.sets) {
            w.row("    {:32} kind {}   instances {}", set.name, set.kind, set.instances.size() / 36);
            if (verbose)
                for (unsigned i = 0; i < set.instances.size() / 36; ++i)
                    w.row("      {:4}  {}", i, set.transform(i)??);
        }
    } else if (type == 26) {
        auto tex = Texture::parse(b)??;
        w.row("    Texture  {} x {}   pitch {}   PSM {}   flags {:#x}", tex.width, tex.height, tex.pitch, tex.psm,
              tex.flags);
    }
    return {};
}
inline result<void> sections(DiscAssetSource &src, report_text &w, const path &input, const source &guard,
                             const path &folder, sv selected, bool overwrite, bool quick) {
    std::string text;
    auto full_sink = [&](bytes b) -> result<void> {
        if (text.size() + b.size() > limits{}.metadata)
            return fail(error_code::capacity_exceeded, operation::write);
        text += text_view(b);
        return {};
    };
    report_text full(full_sink, {quick});
    std::array<size, 16> pos{};
    unsigned headings = 0;
    auto heading = [&](unsigned n) {
        if (n == headings + 1 && n <= 15)
            pos[headings++] = text.size();
    };
    full.on_heading(heading);
    atlas::generate(full, input, guard, src.fs, catalog::render)??;
    full.finish()??;
    if (full.issues || headings != 15)
        return fail(error_code::inconsistent_metadata, operation::volume);
    pos[0] = 0;
    pos[15] = text.size();
    for (unsigned i = 1; i <= 15; ++i) {
        auto part = sv(text).substr(pos[i - 1], pos[i] - pos[i - 1]);
        if (!selected.empty()) {
            if (selected == "names" && i == 10) {
                auto index = part.find("  RECOVERED NAME INDEX");
                if (index == sv::npos)
                    continue;
                part.remove_prefix(index);
            }
            if ((selected == "groups" && i == 10) || (selected == "names" && (i == 9 || i == 10 || i == 12)) ||
                (selected == "coverage" && (i == 6 || i == 13)) || (selected == "validation" && i >= 14)) {
                w.flush();
                for (auto line : part | std::views::split('\n'))
                    w.line(sv(line.begin(), line.end()));
            }
            continue;
        }
        auto name = std::format("{:02}.txt", i);
        std::string file(part);
        file += "  STATUS   COMPLETE\n";
        save(folder / file_path(name), overwrite, as_bytes(file))??;
        w.row("{}   {:7} rows   {:10} bytes   {}", name, std::ranges::count(file, '\n'), file.size(),
              hash(as_bytes(file), w)??);
    }
    return {};
}
struct Options {
    sv command, section;
    path input, output;
    unsigned group = ~0u, child = ~0u;
    bool overwrite{}, stored{}, decoded_dump{}, split{}, quick{}, gather{}, resource{};
};
inline result<Options> parse(std::span<const std::string> args) {
    auto bad = fail(error_code::invalid_argument, operation::open);
    if (args.size() < 4)
        return bad;
    Options opt{};
    opt.command = args[0];
    opt.input = file_path(args[1]);
    for (unsigned i = 2; i < args.size(); ++i) {
        auto &a = args[i];
        if (a == "--overwrite" && !opt.overwrite)
            opt.overwrite = true;
        else if (a == "--stored" && !opt.stored)
            opt.stored = true;
        else if (a == "--decoded" && !opt.decoded_dump)
            opt.decoded_dump = true;
        else if (a == "--quick" && !opt.quick)
            opt.quick = true;
        else if (a == "--gather" && !opt.gather)
            opt.gather = true;
        else if (++i >= args.size() || args[i].empty())
            return bad;
        else if ((a == "--output" || a == "--split") && opt.output.empty()) {
            opt.output = file_path(args[i]);
            opt.split = a == "--split";
        } else if (a == "--section" && opt.section.empty())
            opt.section = args[i];
        else if (a == "--group" || a == "--resource" || a == "--child") {
            auto &v = a == "--child" ? opt.child : opt.group;
            if (v != ~0u)
                return bad;
            sv value = args[i];
            auto last = value.data() + value.size();
            auto parsed = std::from_chars(value.data(), last, v);
            if (parsed.ec != std::errc{} || parsed.ptr != last || v == ~0u)
                return bad;
            if (a == "--resource")
                opt.resource = true;
        } else
            return bad;
    }
    auto c = opt.command, s = opt.section;
    if (opt.output.empty() || (opt.child != ~0u && (opt.group == ~0u || opt.resource)) ||
        (c != "dump" && (opt.stored || opt.decoded_dump)) ||
        (c != "report" && (opt.split || !s.empty() || opt.quick)))
        return bad;
    if (c == "report") {
        if (opt.group != ~0u || opt.split != s.empty() || (opt.quick && (s == "taxonomy" || s == "unknown")) ||
            (!s.empty() && s != "groups" && s != "names" && s != "taxonomy" && s != "unknown" && s != "coverage" &&
             s != "validation"))
            return bad;
    } else if (c == "stages") {
        if (opt.group != ~0u)
            return bad;
    } else if (c == "stage") {
        if (opt.group == ~0u || opt.child != ~0u || opt.resource)
            return bad;
    } else if (c == "textures") {
        if (opt.child != ~0u || opt.resource)
            return bad;
    } else if (c == "texture") {
        if (opt.group == ~0u || (!opt.resource && opt.child == ~0u))
            return bad;
    } else if (c == "dump") {
        if (opt.group == ~0u || opt.stored == opt.decoded_dump)
            return bad;
    } else
        return bad;
    return opt;
}
inline result<void> assets_report(DiscAssetSource &src, report_text &w, const Options &opt) {
    auto c = opt.command;
    bool preview = c == "texture" || c == "textures",
         single = c == "texture" || c == "dump" && (opt.resource || opt.child != ~0u);
    unsigned matched = 0, empty = 0, groups = 0;
    std::map<unsigned, unsigned> types;
    if (opt.group != ~0u) {
        auto r = src.lookup(opt.group)??;
        if (opt.resource == (r.type == 19))
            return fail(error_code::invalid_argument, operation::lookup, opt.group);
    }
    if (c == "stage") {
        for (unsigned world = 0; world < 12; ++world)
            for (unsigned stage = 1; stage <= 19; ++stage) {
                if (stage_id(world, stage) != opt.group)
                    continue;
                auto snapshot = src.load_stage({world, stage})??;
                w.row("Verified dependencies   world {}   environment {}   stage {}   {} payloads", snapshot.world,
                      snapshot.environment, snapshot.group, snapshot.arena.entries().size());
                break;
            }
    }
    if (preview) {
        w.line("RGBA8 previews   |   indexed CLUT bits 3/4 swapped   |   byte alpha doubled and saturated");
        w.line(
            "GENERATED ID                 WIDTH HEIGHT PITCH PSM FLAGS   RGBA8 XXH3-128                     PNG XXH3-128");
    } else
        w.line(
            "GENERATED ID                 TYPE FLAGS    OFFSET      STORED    CONSUMED    OUTPUT     OUTPUT XXH3-128");
    for (unsigned i = 0; i < src.archive.slots.size(); ++i) {
        unsigned id = src.archive.first + i;
        if (opt.group != ~0u && opt.group != id)
            continue;
        auto r = src.lookup(id);
        if (!r) {
            auto x = src.archive.slots[i];
            if (opt.section == "unknown" && !x.zero())
                w.row("{}   EXCLUDED   type {}   offset {}   stored {}   flags {:#x}", key({id}), x.type, x.offset,
                      x.stored, x.flags);
            continue;
        }
        if (preview && r->type != 19 && r->type != 26)
            continue;
        if (r->type == 19 && !preview) {
            auto slots = src.archive.children(*r, 84)??;
            ++groups;
            w.row("GROUP {}   {} slots   offset {}   stored {}", key({id}), slots.size(), r->offset, r->stored);
            for (unsigned j = 0; j < slots.size(); ++j)
                if (!slots[j].stored) {
                    ++empty;
                    w.row("  {}   EMPTY", key({id, j}));
                }
        }
        auto arena = src.load(std::span(&id, 1))??;
        for (auto &e : arena.entries()) {
            auto type = e.header.type;
            if (opt.child != ~0u && e.id.child != opt.child)
                continue;
            auto b = arena.view(arena.find(e.id)??)??;
            auto name = key(e.id);
            if (preview) {
                if (type != 26)
                    continue;
                auto t = Texture::parse(b)??;
                std::vector<std::byte> rgba(size(t.width) * t.height * 4);
                t.rgba8(rgba)??;
                auto encoded = png::encode(t.width, t.height, rgba)??;
                save(single ? opt.output : opt.output / file_path(name + ".png"), opt.overwrite, encoded)
                    ??;
                w.row("{:28} {:5} {:6} {:5} {:3} {:5}   {}   {}", name, t.width, t.height, t.pitch, t.psm, t.flags,
                      hash(rgba, w)??, hash(encoded, w)??);
            } else {
                if (opt.section == "unknown" && (type == 26 || type == 42 || type == 43))
                    continue;
                auto payload = b;
                if (opt.stored)
                    payload = src.read(e.header)??;
                w.row("{:28} {:4} {:5} {:10} {:11} {:11} {:9}     {}", name, type, e.header.flags, e.header.offset,
                      e.header.stored, e.lengths.consumed, payload.size(), hash(payload, w)??);
                if (c == "dump")
                    save(single ? opt.output : opt.output / file_path(name + ".bin"), opt.overwrite, payload)
                        ??;
                else
                    describe(w, type, b, c == "stage")??;
            }
            ++types[type];
            ++matched;
        }
    }
    if (!matched && (!groups || single || c == "dump"))
        return fail(error_code::not_found, operation::lookup, opt.group);
    for (auto [type, n] : types)
        w.row("Type {:3}   {:5} entries", type, n);
    if (preview)
        w.row("Total {} payloads   PNG round trips verified", matched);
    else
        w.row("Total {} payloads   {} groups   {} empty slots", matched, groups, empty);
    return {};
}
inline result<void> run(std::span<const std::string> args) {
    if (!args.empty() && (args[0] == "research" || (args[0] == "report" && std::ranges::none_of(args, [](sv a) {
                                                        return a == "--section" || a == "--split";
                                                    }))))
        return report_command(args, catalog::render);
    auto opt = parse(args)??;
    auto guard = open_file(opt.input)??;
    auto src = DiscAssetSource::open(opt.input, opt.gather)??;
    auto c = opt.command;
    if (c == "texture" || (c == "dump" && (opt.resource || opt.child != ~0u))) {
        auto ignore_sink = [](bytes) -> result<void> { return {}; };
        report_text ignore(ignore_sink);
        return assets_report(src, ignore, opt);
    }
    auto target = opt.output;
    if (opt.split || c == "textures" || c == "dump") {
        directory(target)??;
        target /= file_path(opt.split ? "INDEX.txt" : "manifest.txt");
    }
    auto emit = [&](const writer &sink) -> result<void> {
        report_text w(sink);
        if (c == "stages")
            stages(src, w)??;
        else if (c == "report" && opt.section != "taxonomy" && opt.section != "unknown")
            sections(src, w, opt.input, guard, opt.output, opt.section, opt.overwrite, opt.quick)??;
        else
            assets_report(src, w, opt)??;
        w.line("  STATUS   COMPLETE");
        return w.finish();
    };
    norma::publish_file(target, opt.overwrite, emit)??;
    return {};
}
}
