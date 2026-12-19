export module hoshino:effects;
import std;
import :reflection;

export namespace hoshino {
using std::meta::effect_class;

inline constexpr effect_class hot_effects = effect_class::allocate | effect_class::deallocate | effect_class::io |
                                            effect_class::blocking | effect_class::throws | effect_class::unknown;
inline constexpr effect_class impure_effects =
    hot_effects | effect_class::static_write | effect_class::nondeterministic;

// An annotation that rejects a definition whose effect summary intersects `classes`.
struct effect_policy {
    effect_class classes;
    const char *name;
    consteval void on_function_defined(std::meta::info fn) const {
        using namespace std::meta;
        const auto who = has_identifier(fn) ? std::string(identifier_of(fn)) : std::string(display_string_of(fn));
        effects::require(fn, classes, std::string(name) + ": " + who + " may perform a forbidden effect: ");
    }
};
// Keep the value structural, including in EXPECT_EFFECTS! macro arguments.
struct forbid {
    effect_class classes;
    template <class... E> requires (std::same_as<E, effect_class> && ...)
    consteval forbid(E... e) : classes((effect_class::none | ... | e)) {}
    consteval void on_function_defined(std::meta::info fn) const {
        effect_policy{classes, "hoshino::forbid"}.on_function_defined(fn);
    }
};
consteval {
    using namespace std::meta::effects;
    model(^^__builtin_sinf, performs{});
    model(^^__builtin_cosf, performs{});
    model(^^__builtin_tanf, performs{});
    model(^^__builtin_asinf, performs{});
    model(^^__builtin_acosf, performs{});
    model(^^__builtin_atanf, performs{});
    model(^^__builtin_atan2f, performs{});
    model(^^__builtin_expf, performs{});
    model(^^__builtin_logf, performs{});
    model(^^__builtin_powf, performs{});
    model(^^__builtin_fmodf, performs{});
    model(^^__builtin_sin, performs{});
    model(^^__builtin_cos, performs{});
    model(^^__builtin_atan2, performs{});
}
inline constexpr effect_policy hot{hot_effects, "hoshino::hot"};
inline constexpr effect_policy pure{impure_effects, "hoshino::pure"};
// Audit two representative operations whose first argument is the same shared object.
consteval bool shared_access(std::meta::info left, std::meta::info right,
                             std::initializer_list<std::meta::info> handoff,
                             std::initializer_list<std::meta::info> left_only = {},
                             std::initializer_list<std::meta::info> right_only = {},
                             std::initializer_list<std::meta::info> owned_buffers = {}) {
    using namespace std::meta;
    if (parameters_of(left).size() != 1 || parameters_of(right).size() != 1) return false;
    auto shared = remove_cvref(type_of(parameters_of(left).front()));
    if (shared != remove_cvref(type_of(parameters_of(right).front()))) return false;
    auto accesses = [=](info fn) {
        auto object = parameters_of(fn).front();
        return remap(effects_of(fn), [=](effect e) {
            if (e.root == root_kind::parameter && e.entity == object) {
                e.root = root_kind::region;
                e.entity = shared;
                if (e.path_length && e.path[0].kind == step_kind::member &&
                    std::ranges::contains(owned_buffers, e.path[0].member))
                    e.path_length = 1;
            }
            return e;
        });
    };
    auto touches = [](const effect &e, std::initializer_list<info> fields) {
        for (auto step : e.steps())
            if (step.kind == step_kind::member && std::ranges::contains(fields, step.member)) return true;
        return false;
    };
    auto valid = [&](const auto &effects, std::initializer_list<info> forbidden) {
        if (has_unknown_effects(effects) || is_widened(effects)) return false;
        for (const auto &e : effects)
            if ((e.kind == effect_kind::write || e.kind == effect_kind::leak) &&
                touches(e, forbidden)) return false;
        return true;
    };
    auto a = accesses(left), b = accesses(right);
    if (!valid(a, right_only)) reflection::reject("unexpected producer write or incomplete effects", left);
    if (!valid(b, left_only)) reflection::reject("unexpected consumer write or incomplete effects", right);
    auto conflicts = conflict_witnesses(a, b);
    if (conflicts.empty()) reflection::reject("no shared access found", left);
    for (const auto &[x, y] : conflicts)
        if (!touches(x, handoff) || !touches(y, handoff)) {
            auto path = [](const effect &e) {
                auto name = std::to_string(unsigned(e.root));
                if (e.entity != info{}) name += " " + reflection::name_of(e.entity);
                for (auto step : e.steps())
                    if (step.kind == step_kind::member) name += "." + reflection::name_of(step.member);
                return name;
            };
            reflection::reject("unexpected shared access " + path(x) + " and " + path(y), left);
        }
    return true;
}
}
