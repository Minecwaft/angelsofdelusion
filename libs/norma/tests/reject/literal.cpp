// expect-error: invalid ISO literal
import std;
import hoshino;
import norma;
constexpr auto p = norma::iso_path<"A/../B">;
int main() {}
