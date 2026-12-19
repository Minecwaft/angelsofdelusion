// expect-error: hoshino::pure: invalid may perform a forbidden effect
import std;
import hoshino;
import norma;
int count{};
void f() noexcept(false);
[[=hoshino::pure]] void invalid() {
    std::vector<int> v;
    v.push_back(1);
}
int main() {}
