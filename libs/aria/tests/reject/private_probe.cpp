// expect-error: 'aria::testing' has not been declared
import aria;
int main() { (void)&aria::testing::probe::read; }
