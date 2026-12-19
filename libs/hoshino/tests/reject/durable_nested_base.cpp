// expect-error: hoshino: durable values cannot have base classes
import std;
import hoshino.settings;

struct common { int volume; };
struct audio : common { int balance; };
struct options { audio sound; };

using store = hoshino::settings<options, 1>;

int main() {
    options value{};
    auto image = store::save(value);
    return int(image.size());
}
