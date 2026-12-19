export module miyako.ecs:codegen;
export import std;
export import hoshino;
export import reisa;
export import :core;

export namespace miyako {
namespace detail {
consteval std::string sanitize_ident(std::string_view raw, char prefix) {
    std::string out;
    out.reserve(raw.size() + 1u);
    if (raw.empty() || (raw[0] >= '0' && raw[0] <= '9')) {
        out.push_back(prefix);
    }
    for (char c : raw) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_') {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
    }
    return out;
}


consteval std::string extract_static_str(std::meta::info spec_t, std::string_view member_ident) {
    using namespace std::meta;
    const info dt = remove_cvref(dealias(spec_t));
    for (info m : static_data_members_of(dt, access_context::unchecked())) {
        if (has_identifier(m) && identifier_of(m) == member_ident) {
            return std::string(extract<const char*>(constant_of(m)));
        }
    }
    throw "miyako: missing static name metadata on DSL node";
}

consteval bool resource_input(std::meta::info t) {
    return !std::meta::annotations_of_with_type(t, ^^::reisa::resource).empty();
}

// Arguments need only their canonical type and whether the call can mutate it.
struct CallableParamSpec {
    std::meta::info type{};
    bool write{};
    consteval bool duration() const { return type == ^^float || type == ^^double; }
    consteval bool component() const { return !duration() && type != ^^::reisa::entity; }
};

struct CallableSig {
    std::meta::info callable_info{};
    std::meta::info return_type{};
    bool is_lambda_obj{false};
    std::vector<CallableParamSpec> params{};

    consteval std::meta::token_sequence call(std::meta::info fn, std::meta::token_sequence dt) const {
        using namespace std::meta;
        auto argument = [dt](const CallableParamSpec& p) {
            const info t = p.type;
            if (p.duration()) return ^^{ static_cast<$t>($dt) };
            if (t == ^^::reisa::entity) return ^^{ entity };
            if (!has_identifier(t)) throw "miyako: component parameters must be named";
            return ^^{ ${id(identifier_of(t))} };
        };
        return ^^{ ($fn)(${params | std::views::transform(argument)...}) };
    }
};

consteval std::meta::token_sequence predicate_call(const CallableSig& sig, std::meta::info fn) {
    const auto expr = sig.call(fn, ^^{ 0 });
    return ^^{ static_cast<bool>($expr) };
}

consteval bool is_same_base_template(std::meta::info t, std::meta::info tmpl) {
    using namespace std::meta;
    const info dt = remove_cvref(dealias(t));
    return has_template_arguments(dt) && template_of(dt) == tmpl;
}

consteval std::meta::info resolve_call_operator(std::meta::info raw_fn_or_obj) {
    using namespace std::meta;
    if (is_function(raw_fn_or_obj)) return raw_fn_or_obj;
    const info obj_type = remove_cvref(dealias(is_type(raw_fn_or_obj) ? raw_fn_or_obj : type_of(raw_fn_or_obj)));
    if (is_pointer_type(obj_type) && is_function_type(remove_pointer(obj_type)))
        return remove_pointer(obj_type);
    if (is_class_type(obj_type)) {
        for (info m : members_of(obj_type, access_context::unchecked())) {
            if (is_function(m) && !is_function_template(m) && is_operator_function(m) &&
                operator_of(m) == op_parentheses) {
                return m;
            }
        }
    }
    return info{};
}

consteval CallableSig inspect_callable(std::meta::info fn_nttp) {
    using namespace std::meta;
    CallableSig sig{};
    if (fn_nttp == info{}) return sig;
    const info nttp_type = remove_cvref(dealias(type_of(fn_nttp)));
    if (nttp_type == dealias(^^std::nullptr_t)) return sig;

    sig.callable_info = nttp_type == ^^std::meta::info ? extract<info>(fn_nttp) : fn_nttp;
    sig.is_lambda_obj = (nttp_type != ^^std::meta::info) && !is_function(fn_nttp) && is_class_type(nttp_type);
    const info op = resolve_call_operator(sig.callable_info);
    if (op == info{})
        throw "miyako: Action/Condition callable must be a non-generic function, function pointer, or stateless non-generic lambda";

    sig.return_type = dealias(return_type_of(op));
    for (info p : parameters_of(op)) {
        // A function type exposes parameter types, a declaration exposes parameters.
        const info raw = is_function(op) ? type_of(p) : p;
        const info value = remove_reference(raw);
        const info t = remove_cvref(dealias(raw));
        const bool reference = is_lvalue_reference_type(raw);
        CallableParamSpec param{t, reference && !is_const(value)};
        if (param.component() && resource_input(t)) {
            if (!reference || !is_const(value) || is_volatile(value))
                throw "miyako: resources must be read by const reference";
            if (t == ^^::miyako::tick_dt) throw "miyako: use dt for tick duration";
        }
        sig.params.push_back(param);
    }
    return sig;
}

/// Emits tokens inside a generated each() body (see emit_each) that invoke the reflected
/// callable with its arguments: the tick length for float/double parameters, `entity`, and the
/// lambda parameter named after each component, which is the component's reference.
consteval std::meta::token_sequence emit_callable_invoke(const CallableSig& sig,
                                                         std::size_t unique_id,
                                                         std::meta::token_sequence dt_expr,
                                                         std::meta::token_sequence* out_result_var = nullptr) {
    using namespace std::meta;
    const auto call_expr = sig.call(sig.callable_info, dt_expr);

    if (out_result_var) {
        const auto rvar = id("_miyako_ret_", unique_id);
        *out_result_var = ^^{ $rvar };
        if (sig.return_type == ^^void) {
            return ^^{
                $call_expr;
                const ::miyako::Status $rvar = ::miyako::Status::running;
            };
        }
        return ^^{
            const auto $rvar = $call_expr;
        };
    }

    return ^^{
        $call_expr;
    };
}

consteval void collect_sig_rw(const CallableSig& sig,
                              std::vector<std::meta::info>& reads_out,
                              std::vector<std::meta::info>& writes_out) {
    for (auto p : sig.params) if (p.component()) {
        auto& out = p.write ? writes_out : reads_out;
        if (!std::ranges::contains(out, p.type)) out.push_back(p.type);
    }
}

consteval bool contains_type(const std::vector<std::meta::info>& v, std::meta::info t) {
    t = std::meta::dealias(t);
    for (std::meta::info x : v)
        if (std::meta::dealias(x) == t) return true;
    return false;
}

/// The members of a miyako::group<Ts...>.
consteval std::vector<std::meta::info> group_members(std::meta::info group_t) {
    using namespace std::meta;
    const info g = remove_cvref(dealias(group_t));
    if (!has_template_arguments(g) || template_of(g) != ^^::miyako::group) {
        throw "miyako: a model's group must be miyako::group<Components...>";
    }
    std::vector<info> out;
    for (info t : template_arguments_of(g)) {
        if (resource_input(dealias(t)))
            throw "miyako: resources are system inputs, not entity group members";
        out.push_back(dealias(t));
    }
    return out;
}

struct EachTerms {
    std::meta::token_sequence terms, params;
    std::meta::token_sequence inputs{}, arguments{}, bind{};
};

// All query forms use group order. A write dominates a read and a filter has
// no argument. Only row callables can bind resources outside the entity group.
consteval void visit_terms(std::meta::info group, const std::vector<std::meta::info>& reads,
                           const std::vector<std::meta::info>& writes, auto emit, EachTerms* rows = nullptr) {
    using namespace std::meta;
    const auto members = group_members(group);
    for (info t : reads) {
        if (rows && resource_input(t)) {
            const auto name = id(identifier_of(t));
            rows->inputs += ^^{ , const $t& $name };
            rows->arguments += ^^{ , ::std::as_const(reg).template resource<$t>() };
            rows->bind += ^^{ const $t& $name = ::std::as_const(reg).template resource<$t>(); };
        } else if (!contains_type(members, t))
            throw "miyako: a pass reads a component that is not in the model's group";
    }
    for (info t : writes)
        if (!contains_type(members, t))
            throw "miyako: a pass writes a component that is not in the model's group";
    for (info t : members)
        emit(t, contains_type(writes, t) ? ^^::reisa::write :
                contains_type(reads, t) ? ^^::reisa::read : ^^::reisa::with);
}

enum class pass_form { row, chunk };
consteval EachTerms each_terms(std::meta::info group, const std::vector<std::meta::info>& reads,
                               const std::vector<std::meta::info>& writes, pass_form form = pass_form::row) {
    using namespace std::meta;
    EachTerms out{};
    std::vector<token_sequence> terms, params;
    const bool row = form == pass_form::row;
    if (row) params.push_back(^^{ ::reisa::entity entity });
    visit_terms(group, reads, writes, [&](info t, info access) {
        const info term = substitute(access, {t});
        terms.push_back(^^{ $term });
        if (access == ^^::reisa::with) return;
        if (!has_identifier(t)) throw "miyako: group components must be named structs";
        const auto name = id(row ? "" : "_c_", identifier_of(t));
        if (!row) params.push_back(^^{ auto $name });
        else if (access == ^^::reisa::write) params.push_back(^^{ $t& $name });
        else params.push_back(^^{ const $t& $name });
    }, row ? &out : nullptr);
    out.terms = ^^{ ${terms...} };
    out.params = ^^{ ${params...} };
    return out;
}

template <class... Terms>
struct term_list {
    template <class W>
    static auto query(W& w) noexcept { return w.template query<Terms...>(); }
};

struct ColumnQuery {
    std::meta::info type;
    std::span<const std::meta::info> columns;
    consteval std::size_t index(std::meta::info t) const {
        const auto it = std::ranges::find(columns, std::meta::dealias(t));
        if (it == columns.end()) throw "miyako: no view for this component";
        return it - columns.begin();
    }
};

consteval ColumnQuery column_query(std::meta::info group, const std::vector<std::meta::info>& reads,
                                   const std::vector<std::meta::info>& writes) {
    using namespace std::meta;
    std::vector<info> terms, columns;
    visit_terms(group, reads, writes, [&](info t, info access) {
        terms.push_back(substitute(access, {t}));
        if (access != ^^::reisa::with) columns.push_back(t);
    });
    return {substitute(^^term_list, terms), std::define_static_array(columns)};
}

template<class World,class State,class Queue>
consteval bool valid_model() {
    constexpr auto state=World::template info_of<State>;
    constexpr auto events=World::template info_of<Queue>;
    static_assert(state.kind==reisa::layout::soa && state.storage==reisa::backend_kind::table,
                  "miyako: model state must use table SoA storage");
    static_assert(events.storage==reisa::backend_kind::event && events.event_capacity &&
                  requires(Queue q) { {q.target} -> std::same_as<reisa::entity&>; },
                  "miyako: transitions require a bounded event queue with entity targets");
    return true;
}

/// The bulk kernels load whole columns, so the components they read must be stored soa.
template <class World, class T>
consteval bool is_soa() {
    return World::template info_of<T>.kind == ::reisa::layout::soa;
}

/// `world_expr.query<terms...>().each([&](entity, components...) body)` over the group.
consteval std::meta::token_sequence emit_each(std::meta::info group_t,
                                              const std::vector<std::meta::info>& reads,
                                              const std::vector<std::meta::info>& writes,
                                              std::meta::token_sequence world_expr,
                                              std::meta::token_sequence body) {
    const EachTerms et = each_terms(group_t, reads, writes);
    const auto terms = et.terms;
    const auto params = et.params;
    const auto bind=et.bind;
    return ^^{ {
        $bind
        ($world_expr).template query<$terms>().each([&]($params) { $body });
    } };

}

using hoshino::reflection::member_ptr_traits;

/// The member reflection behind a pointer to data member, so code given &Owner::field can name
/// the same field of reisa's generated column view (view.[:member_of<Ptr>():]).
template <auto Ptr>
consteval std::meta::info member_of() {
    return std::meta::member_of_pointer(std::meta::reflect_constant(Ptr));
}

/// The column of reisa's generated view `View` for the field behind Ptr (views name their columns
/// after the component's fields): view.[:column_of<decltype(view), Ptr>():].p.
template <class View, auto Ptr>
consteval std::meta::info column_of() {
    using namespace std::meta;
    const std::string_view name = identifier_of(member_of<Ptr>());
    for (info m : nonstatic_data_members_of(^^View, access_context::unchecked()))
        if (has_identifier(m) && identifier_of(m) == name)
            return m;
    throw "miyako: the column view has no column for this field";
}

}

namespace detail {
// Generated functions are `inline` unless a callable is a lambda object: a lambda's closure type
// has internal linkage, so a function naming it cannot be inline across TUs.
consteval std::meta::token_sequence function_qualifier(bool uses_lambda) {
    return uses_lambda ? ^^{} : ^^{ inline };
}

// `enum class Enum : std::uint32_t { A = 0, B = 1, ... };` plus `count_name` and the `names_name`
// array of display names, in state order.
struct state_entry {
    std::string enumerator;
    std::string display;
};
consteval std::meta::token_sequence emit_state_table(std::string_view enum_name, const std::vector<state_entry>& states,
                                                     std::string_view count_name, std::string_view names_name) {
    using namespace std::meta;
    std::vector<token_sequence> items, names;
    for (std::size_t i = 0; i < states.size(); ++i) {
        const auto ident = id(states[i].enumerator);
        const auto index = reflect_constant(static_cast<std::uint32_t>(i));
        items.push_back(^^{ $ident = ($index) });
        names.push_back(token_sequence{str_lit(states[i].display)});
    }
    const auto n = reflect_constant(states.size());
    const auto e = id(enum_name), count = id(count_name), table = id(names_name);
    return ^^{
        enum class $e : ::std::uint32_t {
            ${items...}
        };
        inline constexpr ::std::size_t $count = ($n);
        inline constexpr ::std::array<::std::string_view, ($n)> $table = {
            ${names...}
        };
    };
}

// Run before on the old state, then reset state_ticks before after and trace.
struct commit_parts {
    std::meta::token_sequence state_enum;   // the generated enum's name
    std::meta::token_sequence skip;         // condition on from_raw/to_raw that skips the entity
    std::meta::token_sequence from_state;   // expression: from_raw as the enum
    std::meta::token_sequence before, after, trace;
};
consteval std::meta::token_sequence emit_commit_transitions(std::meta::info world, std::meta::info ai_state,
                                                            std::meta::info queue, const std::meta::token_sequence& fn_qual,
                                                            const commit_parts& p) {
    const auto& e = p.state_enum;
    const auto& skip = p.skip;
    const auto& from_state = p.from_state;
    const auto& before = p.before;
    const auto& after = p.after;
    const auto& trace_body = p.trace;
    return ^^{
        [[=::hoshino::hot]] $fn_qual ::reisa::result<void> commit_transitions(
            $world& reg,
            ::std::uint64_t tick = 0u,
            ::miyako::trace_ref trace = {}) noexcept {
            auto& _miyako_events = reg.template events<$queue>();
            return _miyako_events.drain_targets([&](::reisa::entity e) noexcept -> ::reisa::result<void> {
                const auto st_res = reg.template get<$ai_state>(e);
                if (!st_res) return {};
                const ::std::uint32_t from_raw = st_res->current_state;
                const ::std::uint32_t to_raw = st_res->next_state;
                if (from_raw == to_raw || ($skip)) return {};
                const $e from_st = $from_state;
                const $e to_st = static_cast<$e>(to_raw);
                $before
                reg.template patch<$ai_state>(e, [&]($ai_state& st) noexcept {
                    st.current_state = to_raw;
                    st.state_ticks = 0u;
                })??;
                $after
                $trace_body
                return {};
            });
        }
    };
}
}
}
