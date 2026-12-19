// expect-error: hoshino: durable values cannot have bit-fields
import std;
import hoshino.settings;

struct options { unsigned volume : 7; unsigned brightness; };

using store = hoshino::settings<options, 1>;

int main() {
    options value{};
    auto image = store::save(value);
    return int(image.size());
}
