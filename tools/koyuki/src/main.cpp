import std;
import hoshino;
import norma;
import mojo.cook;

namespace {
struct title {
    std::wstring_view name;
    norma::result<void> (*cook)(const norma::path &,const norma::path &,bool);
};
constexpr title games[]{{L"mojo",mojo::cook::run}};
int usage(int status) {
    std::println("koyuki mojo <image.cue|image.iso> [--output <file.aod>] [--overwrite]");
    return status;
}
}
int wmain(int argc,wchar_t **argv) {
    using namespace std::literals;
    if(argc==2 && argv[1]==L"--help"sv) return usage(0);
    if(argc<3) return usage(2);
    auto game=std::ranges::find(games,std::wstring_view(argv[1]),&title::name);
    if(game==std::end(games)) return usage(2);
    norma::path input(argv[2]),output;
    bool replace=false;
    for(int i=3;i<argc;++i) {
        if(argv[i]==L"--overwrite"sv && !replace) replace=true;
        else if(argv[i]==L"--output"sv && output.empty() && i+1<argc && *argv[i+1]) output=argv[++i];
        else return usage(2);
    }
    if(output.empty()) {
        auto exe=hoshino::win32::executable_path();
        if(!exe) { std::println("Executable path unavailable"); return 1; }
        output=exe->parent_path()/(std::wstring(game->name)+L".aod");
    }
    if(output.extension()!=L".aod") return usage(2);
    std::error_code ec;
    bool exists=std::filesystem::exists(output,ec);
    if(ec) { std::println("Output unavailable ({})",ec.message()); return 1; }
    if(exists && std::filesystem::equivalent(input,output,ec)) {
        std::println("Input and output refer to the same file.");
        return 2;
    }
    if(exists && !replace) {
        std::println("Output exists. Use --overwrite to replace it.");
        return 1;
    }
    if(ec) { std::println("Input unavailable ({})",ec.message()); return 1; }
    auto start=std::chrono::steady_clock::now();
    auto result=game->cook(input,output,replace);
    if(!result) {
        auto e=result.error();
        std::println("Cook failed  {} / {} (record {}, offset {}, OS {})",
                     hoshino::reflection::enum_name(e.where),hoshino::reflection::enum_name(e.code),e.record,e.at,e.platform.value());
        return 1;
    }
    auto elapsed=std::chrono::duration<double>(std::chrono::steady_clock::now()-start);
    auto path=output.u8string();
    std::println("{}  {:.3f} s",std::string_view(reinterpret_cast<const char *>(path.data()),path.size()),elapsed.count());
    return 0;
}
