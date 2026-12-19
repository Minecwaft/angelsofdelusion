// expect-error: hoshino::hot: allocate may perform a forbidden effect
import std;
import hoshino;
import norma;
[[=hoshino::hot]] void allocate(std::vector<norma::byte_range> &v) { v.push_back({0, 1}); }
int main() {
    std::vector<norma::byte_range> v;
    allocate(v);
}
