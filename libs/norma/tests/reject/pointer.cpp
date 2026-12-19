// expect-error: Norma pointer or reference field
import std;
import hoshino;
import norma;
struct [[=norma::on_disc{8}]] bad {
    unsigned *field;
};
int main() {}
