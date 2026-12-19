// expect-error: duplicate doro severity macro LOG
// Two levels that both claim the LOG macro family must be rejected by the schema check.
import doro;
enum class bad : unsigned char {
    info [[=doro::severity{"LOG", "INFO"}]],
    notice [[=doro::severity{"LOG", "NOTICE"}]],
};
consteval {
    doro::detail::check_severity_schema(^^bad);
}
int main() {}
