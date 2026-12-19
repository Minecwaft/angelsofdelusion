// expect-error: hoshino::forbid: allocates may perform a forbidden effect: allocate
import madi;
[[=madi::Suite{"invalid", "forbid"}, =madi::forbid{madi::allocate}]] void allocates() {
    auto *p = new int(1);
    delete p;
}
consteval { madi::build_runner(); }
