// expect-error: effect declaration or constraint violated
// A logged value whose capture allocates must be rejected by the producer's effect constraint.
module doro;
import :codec;
struct noisy {
    int value;
};
template <> struct doro::detail::record_codec<noisy> {
    template <class Dest> static void encode(Dest &dest, const noisy &n) noexcept {
        auto *leak = new int(n.value);
        capture(dest, *leak);
    }
    static bool render(output &out, reader &in) {
        render_value<int>(out, in);
        return true;
    }
};
void reject_effectful_codec() {
    doro::LOG!(noisy{1});
}
