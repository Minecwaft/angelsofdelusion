// expect-error: hoshino::pure: invalid may perform a forbidden effect
import std;
import hoshino;
import norma;
int count{};
void f() noexcept(false);
[[=hoshino::pure]] void invalid() {
    std::mutex m;
    m.lock();
    m.unlock();
}
int main() {}
