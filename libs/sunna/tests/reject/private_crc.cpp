// expect-error: 'sunna::kernels' has not been declared
import sunna;
int main() { (void)&sunna::kernels::crc32c_soft; }
