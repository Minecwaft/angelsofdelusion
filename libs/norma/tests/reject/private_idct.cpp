// expect-error: 'ref_idct_add' is not a member of 'norma::mpeg2::kernels'
import norma;
import norma.mpeg2;
int main() { (void)&norma::mpeg2::kernels::ref_idct_add; }
