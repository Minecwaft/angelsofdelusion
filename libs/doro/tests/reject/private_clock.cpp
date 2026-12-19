// expect-error: 'doro::testing' has not been declared
import doro;
int main() { (void)&doro::testing::clock; }
