// expect-error: unsupported doro field event.nested.pointer
import doro;
struct Inner {
    int *pointer;
};
struct Outer {
    Inner nested;
};
int main() {
    Outer event{};
    doro::LOG!(event);
}
