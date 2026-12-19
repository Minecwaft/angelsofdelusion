import std;
import norma;
import mojo.preview;
import mojo.tool_args;
import hoshino;

// Isolate fixed-rate scheduling from the driver, DWM and disc reads.
int pacing(unsigned rate,unsigned frames) {
    if(rate<1 || rate>1000) return 2;
    hoshino::clock::frame_pacer pacer;
    auto frequency=double(hoshino::clock::qpc_frequency());
    std::vector<double> errors(frames);
    pacer.limit(rate);
    auto start=hoshino::clock::qpc(),previous=start;
    for(auto &error:errors) {
        pacer.limit(rate);
        auto now=hoshino::clock::qpc();
        error=std::abs((now-previous)/frequency-1./rate)*1e6;
        previous=now;
    }
    std::ranges::sort(errors);
    std::println("{} Hz, {} intervals, {:.3f} Hz measured, absolute error p50 {:.1f} us p99 {:.1f} us max {:.1f} us",
                 rate,frames,frequency*frames/(previous-start),errors[frames/2],errors[frames*99/100],errors.back());
    // Exercise the first presentation after a cap change, including the
    // extra service tick that keeps input live at 30 FPS.
    unsigned divisor=(rate+59)/rate;
    double shortest=std::numeric_limits<double>::max(),longest{};
    for(unsigned i=0;i<16;++i) {
        auto origin=hoshino::clock::qpc();
        pacer.reset(origin,rate*divisor);
        for(unsigned j=0;j<divisor;++j) pacer.limit(rate*divisor);
        double interval=(hoshino::clock::qpc()-origin)*1e3/frequency;
        shortest=std::min(shortest,interval);
        longest=std::max(longest,interval);
    }
    std::println("First frame after 16 resets at {} Hz, min {:.3f} ms max {:.3f} ms",rate,shortest,longest);
    return 0;
}

int preview(int argc, wchar_t **argv) {
    using namespace std::literals;
    using namespace mojo::render;
    if (argc < 5 || argv[3] != L"--output"sv) return 2;
    unsigned stage = 0;
    int i = 5;
    if (i < argc && argv[i] == L"--stage"sv) {
        if (argc < i + 3) return 2;
        auto index = mojo_checks::board_index(argv[i + 1], argv[i + 2]);
        if (!index) return 2;
        stage = *index;
        i += 3;
    }
    preview_scene mode = preview_scene::stage_idle;
    norma::path file;
    preview_size size{};
    unsigned ticks{};
    if (argc == i + 2 && argv[i] == L"--state"sv) {
        file = argv[i + 1];
        if (file.empty()) return 2;
    } else if ((argc == i + 2 || argc == i + 4) && argv[i] == L"--scene"sv) {
        auto scene = parse_preview_scene(norma::path(argv[i + 1]).native_encoded_string());
        if (!scene) return 2;
        mode = *scene;
        if (argc == i + 4) {
            using enum preview_scene;
            if (argv[i + 2] == L"--size"sv) {
                auto extent = lobby_size(argv[i + 3]);
                if (!extent) return 2;
                size = *extent;
            } else if (argv[i + 2] == L"--move"sv &&
                       (mode == wide || mode == aa || mode == ssaa || mode == msaa || mode == scaled)) {
                if (!mojo_checks::number(argv[i + 3], ticks) || !ticks || ticks > 180) return 2;
            } else return 2;
        }
    } else if (argc != i) return 2;
    return mojo::render::preview(argv[2], argv[4], mode, file, stage, size, ticks);
}

int wmain(int argc, wchar_t **argv) {
    using namespace std::literals;
    if (argc == 2 && argv[1] == L"--help"sv) {
        std::println("mojo_frame_bench startup <mojo.aod>");
        std::println("mojo_frame_bench [<image>] [--frames N] [--pace Hz]");
        std::println("mojo_frame_bench preview <image|mojo.aod> --output <new.png> [--stage <world> <number>] "
                     "[--state <reference.p2s> | --scene <scene> [--size <size> | --move <1..180>]]");
        std::print("Scenes");
        for (auto &entry : mojo::render::preview_entries) std::print(" {}", entry.name);
        std::print("\nSizes");
        for (auto &entry : mojo::render::preview_sizes) std::print(" {}", entry.name);
        std::println("\nMovement is available for wide, aa, ssaa, msaa and scaled.");
        return 0;
    }
    if (argc == 3 && argv[1] == L"startup"sv) return mojo::render::startup_bench(argv[2]);
    if (argc >= 2 && argv[1] == L"preview"sv) return preview(argc, argv);
    norma::path image = norma::path(MOJO_ROOT) / "rom" / "Mojo! (USA).cue";
    unsigned frames = 600,rate{};
    for (int i = 1; i < argc; ++i) {
        if (argv[i] == L"--pace"sv || argv[i] == L"--frames"sv) {
            bool limit=argv[i]==L"--pace"sv;
            if(++i==argc) return 2;
            unsigned n=0;
            for(auto ch:std::wstring_view(argv[i])) {
                if(ch<L'0' || ch>L'9' || n>100000) return 2;
                n=n*10+unsigned(ch-L'0');
            }
            if(!n) return 2;
            if(limit) rate=n;
            else frames=std::clamp(n,10u,100000u);
        } else
            image = argv[i];
    }
    if(rate) return pacing(rate,frames);
    return mojo::render::frame_bench(image, frames);
}
