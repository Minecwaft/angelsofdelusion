export module miyako_bench.goap_growth;
export import std;
export import miyako.ecs;
export import madi.bench;

export namespace miyako::growth {
template <FixedString... Names> struct independent {
    template <std::size_t... I>
    static auto domain(std::index_sequence<I...>) -> GoapDomain<
        GoapFacts<GoapFact<Names, bool>...>,
        GoapList<GoapStart<Requires<Names, false>...>>,
        GoapList<GoapGoal<0, Requires<Names, true>...>>,
        GoapList<GoapBinding<I + 1, GoapAction<Names, 1, Effects<Names, true>>>...>>;
    using type = decltype(domain(std::make_index_sequence<sizeof...(Names)>{}));
};
template <auto Pick, unsigned Worlds> inline void batch() noexcept {
    unsigned sum = 0;
    for (unsigned i = 0; i < 65536; ++i)
        sum += Pick(((i * 2654435761u) >> 16) % Worlds);
    madi::bench::do_not_optimize!(sum);
}
}
