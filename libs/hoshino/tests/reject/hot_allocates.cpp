// expect-error: hoshino::hot: grow may perform a forbidden effect
import std;
import hoshino;

[[=hoshino::hot]] void grow(std::vector<int> &v) { v.push_back(1); }

int main() {
    std::vector<int> v;
    grow(v);
}
