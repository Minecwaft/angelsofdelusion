// expect-error: non-deleted void() function
import madi;
[[=madi::Suite{"invalid"}]] int bad(int) { return 1; }
consteval { madi::build_runner(); }
