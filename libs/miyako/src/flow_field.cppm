export module miyako.ecs:flow_field;
import std;
import hoshino;
import reisa;
import :core;
import :codegen;

export namespace miyako {
/// Samples `field` into the velocity fields VX, VY of every entity in Group from its position
/// fields X, Y. Call it from the title's tick (it takes the snapshot and scale, which a reisa system
/// cannot). The four fields' components must be stored soa: the sampler gathers whole columns.
template <class Grid, class Group, auto X, auto Y, auto VX, auto VY, class World>
[[nodiscard]] inline reisa::result<void> steer_flow(World& w, const typename Grid::Snapshot& field, float cell_size, float speed) noexcept {
    static_assert(std::meta::reflect_constant(VX) != std::meta::reflect_constant(VY),
                  "flow velocity outputs must be distinct fields");
    using XO = typename hoshino::reflection::member_ptr_traits<decltype(X)>::owner;
    using YO = typename hoshino::reflection::member_ptr_traits<decltype(Y)>::owner;
    using VXO = typename hoshino::reflection::member_ptr_traits<decltype(VX)>::owner;
    using VYO = typename hoshino::reflection::member_ptr_traits<decltype(VY)>::owner;
    static_assert(detail::is_soa<World, XO>() && detail::is_soa<World, YO>() && detail::is_soa<World, VXO>() &&
                      detail::is_soa<World, VYO>(),
                  "miyako::steer_flow gathers whole columns; store the position and velocity components soa");
    static constexpr auto query = detail::column_query(^^Group, {^^XO, ^^YO}, {^^VXO, ^^VYO});
    using query_terms = [:query.type:];
    reisa::result<void> status;
    query_terms::query(w).each_chunk([&](const reisa::entity*, auto... args) {
        const auto all = std::make_tuple(args...);
        const std::size_t n = std::get<sizeof...(args) - 1u>(all);
        auto column = [&]<class O, auto P>() {
            const auto view = std::get<query.index(^^O)>(all);
            return view.[: detail::column_of<decltype(view), P>() :].p;
        };
        const float* px = column.template operator()<XO, X>();
        const float* py = column.template operator()<YO, Y>();
        float* vx = column.template operator()<VXO, VX>();
        float* vy = column.template operator()<VYO, VY>();
        if (status) status = Grid::sample(field, cell_size, speed, std::span<const float>(px, n), std::span<const float>(py, n),
                     std::span<float>(vx, n), std::span<float>(vy, n)).transform_error([](auto) noexcept { return reisa::error::invalid_argument; });
    });
    return status;
}
}
