// expect-error: hoshino::pure: count may perform a forbidden effect
import std;
import hoshino;

inline int counter = 0;
[[=hoshino::pure]] void count() noexcept { ++counter; }

int main() { count(); }
