import std;
import norma;
import hoshino;
import mojo.exporter;
import mojo.audio_tool;
import mojo.snapshot;
import mojo.tool_args;
import mojo.reference;
import mojo.audit;
import mojo.diagnostics;
import mojo.connection_check;

int wmain(int argc, wchar_t **argv) {
    constexpr auto usage = R"(mojo_disc report <image> [--quick] --output <file>
mojo_disc state <image> --file <state.p2s> --summary|--actors|--members|--camera|--globals
mojo_disc state-diff <image> --before <state.p2s> --after <state.p2s>
mojo_disc snapshot <image> --ee <eeMemory.bin>
mojo_disc research <image> --output <file>
mojo_disc report <image> --split <directory>
mojo_disc report <image> --section groups|names|coverage|validation|taxonomy|unknown --output <file>
mojo_disc stages <image> --output <file>
mojo_disc stage <image> --group N --output <file>
mojo_disc textures <image> [--group N] --output <directory>
mojo_disc texture <image> (--resource N | --group N --child M) --output <file.png>
mojo_disc dump <image> (--resource N | --group N [--child M]) (--stored | --decoded) --output <file-or-directory>
mojo_disc audio <image> (--list | --verify | --resource N | --all) [--source-rate] --output <report|wav|directory>
mojo_disc probe <image> [--stage <world> <number>]
mojo_disc audit <image> [--campaign]
mojo_disc videos <image>
mojo_disc simulate <image> --stage <world> <number> --ticks <1..72000>
mojo_disc capture <movie.p2m> --frames <map>
mojo_disc replay <image> <movie.p2m> --frames <map> [--trace]
mojo_disc compare-state <image> --file <state.p2s>
mojo_disc check-coop | check-fallback | check-rendezvous
Only check-rendezvous contacts the public service.
Use zero-based movie frames, one per update starting at tick zero.
Use --overwrite for replacement. Asset reads support --gather.)";
    if (argc == 2 && std::wstring_view(argv[1]) == L"--help") {
        std::println("{}", usage);
        return 0;
    }
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        auto u = norma::path(argv[i]).u8string();
        args.emplace_back(reinterpret_cast<const char *>(u.data()), u.size());
    }
    using namespace mojo_checks;
    if (argc == 2) {
        if (args[0] == "check-coop") return check_connection(route::loopback);
        if (args[0] == "check-fallback") return check_connection(route::fallback);
        if (args[0] == "check-rendezvous") return check_connection(route::rendezvous);
    }
    if (argc == 3 && args[0] == "probe") return probe(argv[2]);
    if (argc == 6 && args[0] == "probe" && args[2] == "--stage") {
        auto id = stage_id(argv[4], argv[5]);
        return id ? probe(argv[2], id) : 2;
    }
    if ((argc == 3 || (argc == 4 && args[2] == "--campaign")) && args[0] == "audit")
        return audit(argv[2], argc == 4 ? 10000 : 360);
    if (argc == 3 && args[0] == "videos") return videos(argv[2]);
    if (argc == 8 && args[0] == "simulate" && args[2] == "--stage" && args[5] == "--ticks") {
        auto stage = board_index(argv[4], argv[5]);
        unsigned ticks{};
        if (!stage || !number(argv[7], ticks) || !ticks || ticks > mojo::reference::max_ticks)
            return 2;
        return simulate(argv[2], ticks, {}, {}, *stage);
    }
    if (argc == 5 && args[0] == "capture" && args[2] == "--frames")
        return capture(argv[2], argv[4]);
    if ((argc == 6 || (argc == 7 && args[5] == "--trace")) && args[0] == "replay" && args[3] == "--frames") {
        norma::path image(argv[2]);
        return capture(argv[3], argv[5], &image, argc == 7);
    }
    if (argc == 5 && args[0] == "compare-state" && args[2] == "--file")
        return compare_state(argv[2], argv[4]);
    auto r = argc==6 && args[0]=="state" && args[2]=="--file" ? mojo::snapshot::report(argv[2],argv[4],args[4])
        : argc==7 && args[0]=="state-diff" && args[2]=="--before" && args[4]=="--after" ? mojo::snapshot::compare(argv[2],argv[4],argv[6])
        : argc == 5 && args[0] == "snapshot" && args[2] == "--ee"
        ? mojo::snapshot::report(argv[2], argv[4])
        : !args.empty() && args[0] == "audio" ? mojo::audio_tool::run(args) : mojo::tools::run(args);
    if (r)
        return 0;
    auto e = r.error();
    std::println("FAILED or PARTIAL   {} / {} at {:#x} (record {})", hoshino::reflection::enum_name(e.where),
                 hoshino::reflection::enum_name(e.code), e.at, e.record);
    if (e.code == norma::error_code::invalid_argument) {
        std::println("{}", usage);
        return 2;
    }
    return 1;
}
