// expect-error: unsupported Norma field type
import std;
import hoshino;
import norma;
struct [[=norma::on_disc{4}]] bad {
    std::vector<int> field;
};
int main() {}
