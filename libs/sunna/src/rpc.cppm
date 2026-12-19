export module sunna:rpc;
import hoshino;
import std;
import :api;
import :wire;
import :peer;

export namespace sunna {
struct rpc {
    proto::delivery delivery = static_cast<proto::delivery>(0xff);
    std::uint8_t channel = 1;
    priority pri = priority::normal;
    std::uint16_t id = 0; // 0: derived from the qualified name
};

consteval std::uint16_t rpc_opcode(std::string_view qualified_name) noexcept {
    const auto h = hoshino::fnv1a_32(qualified_name);
    const auto folded = static_cast<std::uint16_t>(h ^ (h >> 16));
    return folded == 0 ? std::uint16_t{1} : folded;
}
}

namespace sunna::detail {
consteval bool variable_rpc(std::meta::info t) {
    using namespace std::meta;
    return is_class_type(t) && has_template_arguments(t) && template_of(t)==^^::sunna::var_bytes;
}
struct rpc_entry {
    std::meta::info fn, payload;
    std::uint16_t opcode;
    std::uint8_t channel;
    proto::delivery delivery;
    priority pri;
    bool takes_peer;
    const char *name;
};

consteval std::string qualified_name(std::meta::info entity) {
    using namespace std::meta;
    std::string name(identifier_of(entity));
    for (info p = parent_of(entity); p != ^^::; p = parent_of(p))
        name = std::string(identifier_of(p)) + "::" + name;
    return name;
}

consteval std::vector<rpc_entry> rpc_entries(std::meta::info scope, std::meta::info state) {
    using namespace std::meta;
    if (!is_namespace(scope))
        reject("sunna::bind_rpc: the protocol must be a namespace", scope);
    const info state_ref = add_lvalue_reference(remove_cvref(dealias(state)));
    std::vector<rpc_entry> out;
    for (info m : members_of(scope, access_context::unchecked())) {
        if (!is_function(m))
            continue;
        const auto tags = annotations_of_with_type(m, ^^::sunna::rpc);
        if (tags.empty())
            continue;
        if (tags.size() != 1)
            reject("sunna::rpc: one annotation per handler", m);
        if (return_type_of(m) != ^^void)
            reject("sunna::rpc: a handler returns void", m);
        // dispatch runs handlers on the network tick, which must not unwind.
        if (!is_noexcept(m))
            reject("sunna::rpc: a handler must be noexcept", m);
        const auto params = parameters_of(m);
        if (params.size() != 2 && params.size() != 3)
            reject("sunna::rpc: a handler takes (State &, const Payload &) or (State &, sunna::peer_id, const Payload &)", m);
        if (dealias(type_of(params[0])) != state_ref)
            reject("sunna::rpc: the first parameter must be State &", m);
        const bool takes_peer = params.size() == 3;
        if (takes_peer && remove_cvref(dealias(type_of(params[1]))) != dealias(^^::sunna::peer_id))
            reject("sunna::rpc: the middle parameter must be sunna::peer_id", m);
        const info payload_param = dealias(type_of(params.back()));
        if (is_rvalue_reference_type(payload_param) ||
            (is_lvalue_reference_type(payload_param) && !is_const(remove_reference(payload_param))))
            reject("sunna::rpc: take the payload by value or const reference", m);
        const info payload = remove_cvref(payload_param);
        if (auto why = wire_violation(payload); !variable_rpc(payload) && !why.empty())
            reject("sunna::rpc payload: " + why, m);
        const auto cfg = extract<::sunna::rpc>(constant_of(tags.front()));
        if (cfg.delivery > proto::delivery::reliable_ordered)
            reject("sunna::rpc: select delivery explicitly", m);
        if (cfg.channel >= proto::max_channels)
            reject("sunna::rpc: channel out of range (proto::max_channels)", m);
        const auto name = qualified_name(m);
        const std::uint16_t opcode = cfg.id != 0 ? cfg.id : ::sunna::rpc_opcode(name);
        for (const auto &e : out)
            if (e.opcode == opcode)
                reject("sunna::rpc: opcode collision with " + std::string(e.name) +
                           "; give one of them an explicit .id",
                       m);
        out.push_back({m, payload, opcode, cfg.channel, cfg.delivery, cfg.pri, takes_peer,
                       std::define_static_string(identifier_of(m))});
    }
    if (out.empty())
        reject("sunna::bind_rpc: the namespace has no [[=sunna::rpc]] handlers", scope);
    return out;
}

consteval std::uint64_t rpc_protocol_fingerprint(std::meta::info scope, std::meta::info state) {
    fnv f;
    f.add(::sunna::protocol_fingerprint);
    f.add(qualified_name(scope));
    for (const auto &e : rpc_entries(scope, state)) {
        f.add(std::string_view(e.name));
        f.add(e.opcode);
        f.add(e.channel);
        f.add(static_cast<std::uint64_t>(std::to_underlying(e.delivery)));
        fold_type(f, e.payload);
    }
    return f.h;
}
}

export namespace sunna {
template <std::meta::info Scope, class State>
inline constexpr std::uint64_t rpc_fingerprint = detail::rpc_protocol_fingerprint(Scope, ^^State);

// The typed sender and dispatcher of one protocol over one host. Holds a reference to the host
// (std::reference_wrapper: no ownership, no raw pointer); the host must outlive it.
template <std::meta::info Scope, class State, class Host> class rpc_binding {
    template <std::uint16_t Op, std::uint8_t Channel, proto::delivery D, priority P, class Payload>
    inline result<void> send_raw(peer_id peer, const Payload &payload) const noexcept {
        if constexpr (requires { Payload::stream_delivery; })
            static_assert(D == Payload::stream_delivery, "sunna: RPC must match its stream delivery");
        std::byte wire[sizeof(std::uint16_t) + sizeof(Payload)];
        const std::uint16_t op = Op;
        std::memcpy(wire, &op, sizeof op);
        if constexpr (detail::variable_rpc(^^Payload)) {
            const auto n = payload.encode(std::span(wire).subspan(sizeof op))??;
            return host_.get().send(peer, Channel, D, P, std::span<const std::byte>(wire, sizeof op+n));
        }
        std::memcpy(wire + sizeof op, &payload, sizeof(Payload));
        return host_.get().send(peer, Channel, D, P, std::span<const std::byte>(wire, sizeof wire));
    }

public:
    static constexpr auto entries = std::define_static_array(detail::rpc_entries(Scope, ^^State));
    static constexpr std::uint64_t fingerprint = rpc_fingerprint<Scope, State>;

    explicit rpc_binding(Host &host) noexcept : host_(host) {}

    // result<void> send_<handler>(peer_id, const Payload &) const noexcept, one per handler.
    consteval {
        using namespace std::meta;
        for (const auto &e : entries) {
            auto op = reflect_constant(e.opcode);
            auto ch = reflect_constant(e.channel);
            auto del = reflect_constant(e.delivery);
            auto pri = reflect_constant(e.pri);
            auto sender = substitute(^^rpc_binding::send_raw,{op,ch,del,pri,e.payload});
            auto name = std::string("send_") + std::string(e.name);
            auto declaration = set_name(declaration_of(sender),std::string_view(name));
            auto args = argument_list_for(declaration);
            queue_injection(^^{
                $declaration {
                    return this->template send_raw<($op), ($ch), ($del), ($pri)>($args);
                }
            });
        }
    }

    consteval {
        using namespace std::meta;
        std::vector<token_sequence> cases;
        for (const auto &e : entries) {
            const auto op = reflect_constant(e.opcode);
            const auto ch = reflect_constant(e.channel);
            const auto pt = e.payload;
            const auto fn = e.fn;
            const auto call = e.takes_peer ? ^^{ $fn(state, peer, payload); } : ^^{ $fn(state, payload); };
            auto decode = detail::variable_rpc(pt) ? ^^{
                const auto payload = $pt::decode(body)??;
            } : ^^{
                if (body.size() != sizeof($pt)) return std::unexpected(::sunna::error::malformed);
                $pt payload{};
                std::memcpy(&payload, body.data(), sizeof($pt));
            };
            cases.push_back(^^{
                case ($op) => {
                    if (channel != ($ch))
                        return std::unexpected(::sunna::error::malformed);
                    $decode
                    $call
                    return true;
                }
            });
        }
        const auto st = ^^State;
        queue_injection(^^{
            static ::sunna::result<bool> dispatch($st &state, ::sunna::peer_id peer, std::uint8_t channel,
                                                  std::span<const std::byte> bytes) noexcept {
                if (bytes.size() < sizeof(std::uint16_t))
                    return false;
                std::uint16_t opcode = 0;
                std::memcpy(&opcode, bytes.data(), sizeof opcode);
                const std::span<const std::byte> body(bytes.data() + sizeof opcode, bytes.size() - sizeof opcode);
                match (opcode) {
                    ${cases...; ^^{}}
                    case _ => { return false; }
                };
            }
        });
    }

    inline Host &host() const noexcept { return host_.get(); }

private:
    std::reference_wrapper<Host> host_;
};

// bind_rpc<^^protocol, State>!(host): the protocol bound to `host` (an rpc_binding).
template <std::meta::info Scope, class State> __macro bind_rpc(auto &host) {
    using namespace std::meta;
    const auto scope = reflect_constant(Scope);
    const auto st = ^^State;
    const auto ht = remove_cvref(type_of(host));
    return ^^{ ::sunna::rpc_binding<($scope), $st, $ht>($host) };
}
}
