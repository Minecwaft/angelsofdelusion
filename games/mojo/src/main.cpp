import std;
import hoshino;
import mojo.render;

int wmain(int argc, wchar_t **) {
    if (argc != 1) {
        std::println("Mojo! accepts no launch arguments.");
        return 2;
    }
    auto executable = hoshino::win32::executable_path();
    if (!executable) {
        std::println("Could not locate the executable folder");
        return 1;
    }
    auto root = executable->parent_path();
    return mojo::render::play(root / "mojo.aod", root / "saves");
}
