export module madi:common;
import std;
import hoshino;

export namespace madi {
// Effect classes for forbid{...} and EXPECT_EFFECTS!.
using effect_class = std::meta::effect_class;
using effect_class::allocate, effect_class::deallocate, effect_class::io, effect_class::blocking,
    effect_class::fence, effect_class::nondeterministic, effect_class::throws, effect_class::static_write,
    effect_class::unknown, effect_class::unbounded, effect_class::leak;


// [[=madi::forbid{madi::allocate, madi::io}]] on any function rejects a definition whose
// effect summary contains one of the classes. EXPECT_EFFECTS! takes the same value.
using hoshino::forbid;
struct tag {
    std::string_view name;
    consteval tag(std::string_view n) : name(std::define_static_string(n)) {}
};
// [[=madi::cases{std::array{std::tuple{1, 2, 3}, ...}}]]: one case per row.
template <class Row, std::size_t N> struct cases {
    std::array<Row, N> rows;
};
template <class Row, std::size_t N> cases(std::array<Row, N>) -> cases<Row, N>;
// [[=madi::types{^^int, ^^float}]] on a test function template: one case per type.
struct types {
    const std::meta::info *list;
    std::size_t count;
    consteval types(std::initializer_list<std::meta::info> l)
        : list(std::define_static_array(l).data()), count(l.size()) {}
};
}
