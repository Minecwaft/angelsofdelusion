// expect-error: madi::Suite applies to a function or a function template, not a variable
import madi;
[[=madi::Suite{"invalid", "variable"}, =madi::types{^^int}]]
inline constexpr auto lambda = []<class T>() {};
consteval { madi::build_runner(); }
