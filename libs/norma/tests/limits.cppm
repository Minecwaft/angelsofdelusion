export module norma_tests.limits;
import norma;
import madi;
export [[=madi::Suite{"limits", "default budget covers dual layer media"}]] void default_limits() {
    madi::EXPECT!(norma::limits{}.source_bytes>8ull<<30);
}
