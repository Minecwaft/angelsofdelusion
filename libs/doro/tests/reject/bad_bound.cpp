// expect-error: a doro bound needs low <= high
// A bound whose low end exceeds its high end is a compile error in the generated validator.
import doro;
struct settings {
    [[=doro::bound{9, 2}]] int depth = 3;
};
int main() {
    return !doro::validate(settings{});
}
