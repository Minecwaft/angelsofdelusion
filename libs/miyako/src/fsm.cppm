export module miyako.ecs:fsm;
import hoshino;
export import std;
export import reisa;
export import :core;
import :codegen;
export import :trace;

export namespace miyako {

/// Attaches a primary behavior callable to a StateMachine::State.
template <auto Fn>
struct Do {
    static constexpr auto fn = Fn;
};

namespace fsm {
template <auto Fn>
using Action = ::miyako::Do<Fn>;
}

/// Attaches an entry hook callable invoked when transitioning into a state.
template <auto Fn>
struct OnEnter {
    static constexpr auto fn = Fn;
};

/// Attaches an exit hook callable invoked when transitioning out of a state.
template <auto Fn>
struct OnExit {
    static constexpr auto fn = Fn;
};

/// Declares a guarded transition edge from the enclosing State to `Target`.
template <FixedString Target, auto Pred>
struct Transition {
    static constexpr auto target_name = Target;
    static constexpr auto predicate = Pred;
    static constexpr const char* _miyako_target = std::define_static_string(Target.view());

    template <class... Args>
    static constexpr decltype(auto) test(Args&&... args) noexcept {
        return Pred(std::forward<Args>(args)...);
    }
};

/// Marks a state as intentionally terminal (suppresses dead-end check in FSM validation).
struct Terminal {};

/// Declarative state node inside a pure C++29 miyako::StateMachine<...>.
template <FixedString Name, typename... Elements>
struct State {
    static constexpr auto name = Name;
    static constexpr const char* _miyako_name = std::define_static_string(Name.view());
};

/// Declarative pure C++29 finite state machine DSL.
template <typename... States>
struct StateMachine {};

namespace fsm::detail {

using namespace ::miyako::detail;

struct FsmTransitionSpec {
    std::string target_name{};
    std::size_t target_index{static_cast<std::size_t>(-1)};
    std::meta::info transition_type{};
    CallableSig pred_sig{};
};

struct FsmStateSpec {
    std::string name{};
    std::size_t index{};
    bool is_terminal{false};
    bool has_action{false};
    CallableSig action_sig{};
    bool has_on_enter{false};
    CallableSig on_enter_sig{};
    bool has_on_exit{false};
    CallableSig on_exit_sig{};
    std::vector<FsmTransitionSpec> transitions{};
    std::vector<std::meta::info> reads{};
    std::vector<std::meta::info> writes{};
};

struct FsmPlan {
    std::vector<FsmStateSpec> states{};
};

consteval FsmPlan analyze_fsm(std::meta::info raw_fsm) {
    using namespace std::meta;
    const info fsm_t = remove_cvref(dealias(raw_fsm));
    if (!has_template_arguments(fsm_t) || template_of(fsm_t) != ^^StateMachine) {
        throw "miyako::StateMachine required for FSM analysis";
    }
    const auto state_types = template_arguments_of(fsm_t);
    if (state_types.empty()) {
        throw "miyako::StateMachine must declare at least one State<...>";
    }

    FsmPlan plan{};
    plan.states.reserve(state_types.size());

    for (std::size_t i = 0; i < state_types.size(); ++i) {
        const info st = remove_cvref(dealias(state_types[i]));
        if (!has_template_arguments(st) || template_of(st) != ^^State) {
            throw "miyako::StateMachine elements must be miyako::State<Name, ...>";
        }
        FsmStateSpec s{};
        s.name = extract_static_str(st, "_miyako_name");
        if (s.name.empty()) {
            throw "miyako::State requires a non-empty name";
        }
        for (const auto& prev : plan.states) {
            if (prev.name == s.name) {
                throw "miyako::StateMachine contains duplicate state names";
            }
        }
        s.index = i;

        const auto args = template_arguments_of(st);
        for (std::size_t k = 1; k < args.size(); ++k) {
            const info elem = remove_cvref(dealias(args[k]));
            if (elem == ^^Terminal) {
                s.is_terminal = true;
            } else if (has_template_arguments(elem) && template_of(elem) == ^^Do) {
                if (s.has_action) {
                    throw "miyako::State allows at most one behavior action (Do<...>)";
                }
                s.has_action = true;
                s.action_sig = inspect_callable(template_arguments_of(elem)[0]);
                collect_sig_rw(s.action_sig, s.reads, s.writes);
            } else if (has_template_arguments(elem) && template_of(elem) == ^^OnEnter) {
                if (s.has_on_enter) {
                    throw "miyako::State allows at most one OnEnter<...> hook";
                }
                s.has_on_enter = true;
                s.on_enter_sig = inspect_callable(template_arguments_of(elem)[0]);
                collect_sig_rw(s.on_enter_sig, s.reads, s.writes);
            } else if (has_template_arguments(elem) && template_of(elem) == ^^OnExit) {
                if (s.has_on_exit) {
                    throw "miyako::State allows at most one OnExit<...> hook";
                }
                s.has_on_exit = true;
                s.on_exit_sig = inspect_callable(template_arguments_of(elem)[0]);
                collect_sig_rw(s.on_exit_sig, s.reads, s.writes);
            } else if (has_template_arguments(elem) && template_of(elem) == ^^Transition) {
                FsmTransitionSpec tr{};
                tr.target_name = extract_static_str(elem, "_miyako_target");
                tr.transition_type = elem;
                tr.pred_sig = inspect_callable(template_arguments_of(elem)[1]);
                collect_sig_rw(tr.pred_sig, s.reads, s.writes);
                s.transitions.push_back(std::move(tr));
            } else {
                throw "miyako::State contains unrecognized element; expected Do, OnEnter, OnExit, Transition, or Terminal";
            }
        }
        plan.states.push_back(std::move(s));
    }

    // Resolve and validate all transition targets against declared states.
    for (auto& s : plan.states) {
        for (auto& tr : s.transitions) {
            std::size_t found = static_cast<std::size_t>(-1);
            for (const auto& dst : plan.states) {
                if (dst.name == tr.target_name) {
                    found = dst.index;
                    break;
                }
            }
            if (found == static_cast<std::size_t>(-1)) {
                throw "miyako::Transition references an undefined target state";
            }
            tr.target_index = found;
        }
    }

    return plan;
}

consteval bool plan_all_reachable(const FsmPlan& plan) {
    if (plan.states.empty()) return false;
    std::vector<bool> vis(plan.states.size(), false);
    std::vector<std::size_t> queue;
    queue.push_back(0u);
    vis[0u] = true;
    for (std::size_t q = 0; q < queue.size(); ++q) {
        const std::size_t cur = queue[q];
        for (const auto& tr : plan.states[cur].transitions) {
            if (!vis[tr.target_index]) {
                vis[tr.target_index] = true;
                queue.push_back(tr.target_index);
            }
        }
    }
    for (bool v : vis) {
        if (!v) return false;
    }
    return true;
}

consteval bool plan_no_dead_ends(const FsmPlan& plan) {
    for (const auto& s : plan.states) {
        if (!s.is_terminal && s.transitions.empty()) {
            return false;
        }
    }
    return true;
}

consteval std::meta::token_sequence emit_pred_call(const CallableSig& sig) {
    return predicate_call(sig, sig.callable_info);
}

/// A hook outside any query (commit_transitions): component arguments are read with world::get
/// and mutable ones written back with world::set.
consteval std::meta::token_sequence emit_hook_call(const CallableSig& sig,
                                                   std::size_t uid,
                                                   std::meta::token_sequence ent_expr,
                                                   std::meta::token_sequence& checks) {
    using namespace std::meta;
    std::vector<token_sequence> pre;
    std::vector<token_sequence> post;
    std::vector<token_sequence> arg_lb;

    for (std::size_t i = 0; i < sig.params.size(); ++i) {
        const auto& p = sig.params[i];
        const info comp_t = p.type;
        if (p.duration()) {
            arg_lb.push_back(^^{ static_cast<$comp_t>(0) });
        } else if (comp_t == ^^::reisa::entity) {
            arg_lb.push_back(ent_expr);
        } else {
            if (resource_input(comp_t)) {
                arg_lb.push_back(^^{ ::std::as_const(reg).template resource<$comp_t>() });
                continue;
            }
            const auto val_v = id("_miyako_hval_", uid, "_", i);
            checks += ^^{ (void)(reg.template get<$comp_t>($ent_expr)??); };
            pre.push_back(^^{
                $comp_t $val_v = reg.template get<$comp_t>($ent_expr)??;
            });
            arg_lb.push_back(^^{ $val_v });
            if (p.write) {
                post.push_back(^^{
                    reg.template set<$comp_t>($ent_expr, $val_v)??;
                });
            }
        }
    }

    const token_sequence args = ^^{ ${arg_lb...} };
    const auto fn = sig.callable_info;
    return ^^{
        ${pre...; ^^{}}
        (${fn})($args);
        ${post...; ^^{}}
    };
}

consteval std::meta::token_sequence build_fsm_tokens(std::meta::info fsm_type,
                                                     std::meta::info world_type,
                                                     std::meta::info group_type,
                                                     std::meta::info ai_state, std::meta::info queue_type) {
    using namespace std::meta;
    const FsmPlan plan = analyze_fsm(fsm_type);
    const std::size_t n_states = plan.states.size();
    ai_state=dealias(ai_state);
    queue_type=dealias(queue_type);
    const auto state_var=id(identifier_of(ai_state));

    std::vector<state_entry> table;
    std::vector<token_sequence> state_tasks;
    std::vector<token_sequence> task_refs_lb;
    std::vector<token_sequence> fused_arms;
    std::vector<token_sequence> trans_arms;
    std::vector<token_sequence> enter_arms;
    std::vector<token_sequence> enter_checks;
    std::vector<token_sequence> exit_checks;
    std::vector<token_sequence> exit_arms;

    // Access of the decide pass (predicates) and the fused pass (actions and predicates).
    std::vector<info> pred_reads, pred_writes, fused_reads, fused_writes{ai_state};

    std::size_t hook_uid = 0;
    bool uses_lambda = false;
    for (const auto& s : plan.states) {
        if ((s.has_action && s.action_sig.is_lambda_obj) ||
            (s.has_on_enter && s.on_enter_sig.is_lambda_obj) ||
            (s.has_on_exit && s.on_exit_sig.is_lambda_obj)) {
            uses_lambda = true;
            break;
        }
        for (const auto& tr : s.transitions) {
            if (tr.pred_sig.is_lambda_obj) {
                uses_lambda = true;
                break;
            }
        }
        if (uses_lambda) break;
    }
    const token_sequence fn_qual = function_qualifier(uses_lambda);

    for (std::size_t i = 0; i < n_states; ++i) {
        const auto& s = plan.states[i];
        const auto s_ident = id(sanitize_ident(s.name, 'S'));
        const auto s_idx_tok = reflect_constant(static_cast<std::uint32_t>(i));
        const auto t_name = id("task_", sanitize_ident(s.name, 'S'));

        table.push_back({sanitize_ident(s.name, 'S'), s.name});
        task_refs_lb.push_back(^^{ ^^$t_name });

        token_sequence action_exec = ^^{};
        std::vector<info> task_reads, task_writes{ai_state};
        if (s.has_action) {
            action_exec = emit_callable_invoke(s.action_sig, i, ^^{ dt });
            collect_sig_rw(s.action_sig, task_reads, task_writes);
            collect_sig_rw(s.action_sig, fused_reads, fused_writes);
        }
        for (const auto& tr : s.transitions) {
            collect_sig_rw(tr.pred_sig, pred_reads, pred_writes);
            collect_sig_rw(tr.pred_sig, fused_reads, fused_writes);
        }

        // One reisa system per state: it runs the state's action on the entities in that state.
        const EachTerms et = each_terms(group_type, task_reads, task_writes);
        const token_sequence terms = et.terms;
        const token_sequence params = et.params;
        const auto resources=et.inputs;
        state_tasks.push_back(^^{
            $fn_qual void $t_name(::reisa::query<$world_type, $terms> q, const ::miyako::tick_dt& _miyako_dt $resources) {
                const float dt = _miyako_dt.seconds;
                q.each([&]($params) {
                    (void)entity;
                    if ($state_var.current_state == ($s_idx_tok)) {
                        $action_exec
                        $state_var.state_ticks += 1u;
                    }
                });
                (void)dt;
            }
        });

        // Transition evaluation arms (exhaustive match over State enum, NO wildcard).
        std::vector<token_sequence> tr_checks;
        for (std::size_t tidx = 0; tidx < s.transitions.size(); ++tidx) {
            const auto& tr = s.transitions[tidx];
            const auto target_ident = id(sanitize_ident(plan.states[tr.target_index].name, 'S'));
            const token_sequence pred_call = emit_pred_call(tr.pred_sig);
            tr_checks.push_back(^^{
                if ($pred_call) {
                    do_return State::$target_ident;
                }
            });
        }
        trans_arms.push_back(^^{
            case State::$s_ident => do -> State {
                ${tr_checks...; ^^{}}
                do_return State::$s_ident;
            };
        });

        // Fused action arms (exhaustive match over State enum).
        fused_arms.push_back(^^{
            case State::$s_ident => {
                $action_exec
                $state_var.state_ticks += 1u;
            }
        });

        // OnExit / OnEnter arms (exhaustive match over State enum).
        token_sequence exit_check, enter_check;
        token_sequence exit_body = ^^{};
        if (s.has_on_exit) {
            exit_body = emit_hook_call(s.on_exit_sig, hook_uid++, ^^{ e }, exit_check);
        }
        exit_arms.push_back(^^{
            case State::$s_ident => {
                $exit_body
            }
        });

        token_sequence enter_body = ^^{};
        if (s.has_on_enter) {
            enter_body = emit_hook_call(s.on_enter_sig, hook_uid++, ^^{ e }, enter_check);
        }
        exit_checks.push_back(^^{ case State::$s_ident => { $exit_check } });
        enter_checks.push_back(^^{ case State::$s_ident => { $enter_check } });
        enter_arms.push_back(^^{
            case State::$s_ident => {
                $enter_body
            }
        });
    }

    const token_sequence task_refs = ^^{ ${task_refs_lb...} };
    const auto n_tok = reflect_constant(n_states);
    const token_sequence state_table = emit_state_table("State", table, "state_count", "state_names");
    const token_sequence commit = emit_commit_transitions(world_type, ai_state, queue_type, fn_qual, {
        .state_enum = ^^{ State },
        .skip = ^^{ from_raw >= ($n_tok) || to_raw >= ($n_tok) },
        .from_state = ^^{ static_cast<State>(from_raw) },
        .before = ^^{
            match (from_st) { ${exit_checks...; ^^{}} }
            match (to_st) { ${enter_checks...; ^^{}} }
            match (from_st) {
                ${exit_arms...; ^^{}}
            }
        },
        .after = ^^{
            match (to_st) {
                ${enter_arms...; ^^{}}
            }
        },
        .trace = ^^{
            ::miyako::record_decision_trace(
                trace, e, tick, from_raw, to_raw,
                ::miyako::TransitionReason::condition, 0u, 0.0f);
        },
    });

    std::vector<info> decide_writes = pred_writes;
    decide_writes.push_back(ai_state);
    const token_sequence decide_pass = emit_each(group_type, pred_reads, decide_writes, ^^{ reg }, ^^{
        const ::std::uint32_t cur_raw = $state_var.current_state;
        if (cur_raw < ($n_tok)) [[likely]] {
            const State cur_st = static_cast<State>(cur_raw);
            const State next_st = match (cur_st) -> State {
                ${trans_arms...; ^^{}}
            };
            const ::std::uint32_t next_raw = static_cast<::std::uint32_t>(next_st);
            if (next_raw != cur_raw) {
                $state_var.next_state = next_raw;
                _miyako_events.mark_target(entity);
            }
        }
    });
    auto make_fused = [&](token_sequence publish) {
        return emit_each(group_type, fused_reads, fused_writes, ^^{ reg }, ^^{
            const ::std::uint32_t cur_raw = $state_var.current_state;
            if (cur_raw < ($n_tok)) [[likely]] {
                const State cur_st = static_cast<State>(cur_raw);
                match (cur_st) {
                    ${fused_arms...; ^^{}}
                }
                const State next_st = match (cur_st) -> State {
                    ${trans_arms...; ^^{}}
                };
                const ::std::uint32_t next_raw = static_cast<::std::uint32_t>(next_st);
                if (next_raw != cur_raw) {
                    $state_var.next_state = next_raw;
                    $publish
                }
            }
        });
    };
    const auto fused_pass = make_fused(^^{ _miyako_events.mark_target(entity); });
    token_sequence folded;
    if (std::ranges::none_of(plan.states, [](const auto& s) { return s.has_on_enter || s.has_on_exit; })) {
        const auto direct = make_fused(^^{
            (void)entity;
            $state_var.current_state = next_raw;
            $state_var.state_ticks = 0u;
        });
        folded = ^^{
            if (!trace && _miyako_events.current().empty()) {
                $direct
                return {};
            }
        };
    }

    return ^^{
        static_assert(::miyako::detail::valid_model<$world_type,$ai_state,$queue_type>());
        $state_table

        [[nodiscard]] constexpr ::std::string_view state_name(State s) noexcept {
            const auto idx = static_cast<::std::size_t>(s);
            return idx < state_names.size() ? state_names[idx] : ::std::string_view{"<invalid>"};
        }
        ${state_tasks...; ^^{}}

        using Schedule = ::reisa::schedule<$world_type, $task_refs>;

        $commit

        $fn_qual void step_transitions($world_type& reg) noexcept {
            auto& _miyako_events = reg.template events<$queue_type>();
            $decide_pass
        }

        [[=::hoshino::hot]] $fn_qual ::reisa::result<void> step_fused(
            $world_type& reg,
            float dt,
            ::std::uint64_t tick = 0u,
            ::miyako::trace_ref trace = {}) noexcept {
            {
                auto& _miyako_events = reg.template events<$queue_type>();
                $folded
                $fused_pass
            }
            return commit_transitions(reg, tick, trace);
        }
    };
}

}

template <typename FSM>
consteval bool validate_fsm() {
    (void)fsm::detail::analyze_fsm(^^FSM);
    return true;
}

template <typename FSM>
consteval bool all_states_reachable() {
    return fsm::detail::plan_all_reachable(fsm::detail::analyze_fsm(^^FSM));
}

template <typename FSM>
consteval bool has_no_dead_ends() {
    return fsm::detail::plan_no_dead_ends(fsm::detail::analyze_fsm(^^FSM));
}

template <typename FSM>
consteval std::size_t state_count_of() {
    return fsm::detail::analyze_fsm(^^FSM).states.size();
}

template <typename FSM, FixedString Name>
consteval std::uint32_t state_id_of() {
    const auto plan = fsm::detail::analyze_fsm(^^FSM);
    for (const auto& s : plan.states) {
        if (s.name == Name.view()) {
            return static_cast<std::uint32_t>(s.index);
        }
    }
    throw "miyako::state_id_of: state name does not exist in StateMachine";
}


/// Language-macro form emitting the compiled FSM directly into the enclosing namespace.
template <typename FSM, typename World, typename Group, typename QueueComp = AiTransitionEvent>
__macro compile_fsm() {
    return fsm::detail::build_fsm_tokens(^^FSM, ^^World, ^^Group, ^^typename model_traits<QueueComp>::state, ^^typename model_traits<QueueComp>::events);
}

}
