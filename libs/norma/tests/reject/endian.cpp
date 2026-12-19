// expect-error: conflicting Norma endian
import std;
import hoshino;
import norma;
struct [[=norma::on_disc{4}]] bad {
    [[=norma::big_endian{}, = norma::little_endian{}]] unsigned field;
};
int main() {}
