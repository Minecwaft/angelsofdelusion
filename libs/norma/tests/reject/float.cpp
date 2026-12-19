// expect-error: unsupported Norma field type
import std;
import hoshino;
import norma;
struct [[=norma::on_disc{4}]] bad {
    float field;
};
int main() {}
