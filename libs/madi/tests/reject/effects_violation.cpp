// expect-error: madi::EXPECT_EFFECTS!(allocating()
import madi;
inline int allocating() { auto *p = new int(2); int v = *p; delete p; return v; }
[[=madi::Suite{"invalid", "effects"}]] void check() {
    madi::EXPECT_EFFECTS!(allocating(), madi::forbid{madi::allocate});
}
consteval { madi::build_runner(); }
