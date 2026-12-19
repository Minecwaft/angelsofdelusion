// expect-error: format error: failed to parse format-spec
import doro;
int main() {
    doro::LOGF!("{:s}", 42);
}
