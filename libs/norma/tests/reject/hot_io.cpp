// expect-error: hoshino::hot: read_disk may perform a forbidden effect
import std;
import hoshino;
import norma;
[[=hoshino::hot]] void read_disk(const norma::path &p) { (void)norma::open_file(p); }
int main() { read_disk({}); }
