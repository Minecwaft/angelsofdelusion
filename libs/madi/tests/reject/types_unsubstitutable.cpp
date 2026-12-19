// expect-error: cannot be instantiated with
import madi;
template <std::integral T> [[=madi::Suite{"invalid", "types"}, =madi::types{^^int, ^^float}]] void integral() {}
consteval { madi::build_runner(); }
