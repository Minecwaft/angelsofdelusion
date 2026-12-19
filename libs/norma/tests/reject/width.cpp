// expect-error: incorrect Norma encoded size
import std;
import hoshino;
import norma;
struct [[=norma::on_disc{3}]] bad {
    unsigned field;
};
int main() {}
