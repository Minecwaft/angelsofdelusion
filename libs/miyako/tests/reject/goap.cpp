import std;
import miyako.ecs;
using namespace miyako;
enum class Kind { a, b };
using Facts = GoapFacts<GoapFact<"flag", bool>, GoapFact<"kind", Kind>>;
using Start = GoapStart<Requires<"flag", false>, Requires<"kind", Kind::a>>;
using Set = GoapBinding<0, GoapAction<"set", 1, Effects<"flag", true>>>;
using Goals = GoapList<GoapGoal<0, Requires<"flag", true>>>;
#if defined(BAD_WORLD)
constexpr GoapLimits limits{1, 64, 64};
#elif defined(BAD_EDGE)
constexpr GoapLimits limits{8, 0, 64};
#elif defined(BAD_POLICY)
constexpr GoapLimits limits{8, 64, 1};
#else
constexpr GoapLimits limits{};
#endif
#if defined(BAD_START)
using S = GoapStart<Requires<"flag", true>>;
#else
using S = Start;
#endif
#if defined(BAD_FACT)
using A = GoapList<GoapBinding<1, GoapAction<"bad", 1, Effects<"absent", false>>>>;
#elif defined(BAD_ENUM)
using A = GoapList<GoapBinding<1, GoapAction<"bad", 1, Effects<"kind", static_cast<Kind>(4)>>>>;
#elif defined(BAD_CONFLICT)
using A = GoapList<GoapBinding<1, GoapAction<"bad", 1, Effects<"flag", false>, Effects<"flag", true>>>>;
#elif defined(BAD_COST)
using A = GoapList<GoapBinding<1, GoapAction<"bad", 0, Effects<"flag", false>>>>;
#elif defined(BAD_BINDING)
using A = GoapList<Set, Set>;
#else
using A = GoapList<Set>;
#endif
#if defined(BAD_WIDTH)
template <std::size_t I> consteval auto key() {
    FixedString s{"f00"};
    s.data[1] = char('0' + I / 10);
    s.data[2] = char('0' + I % 10);
    return s;
}
template <std::size_t... I>
auto many(std::index_sequence<I...>) -> GoapFacts<GoapFact<key<I>(), bool>...>;
static_assert(sizeof(decltype(many(std::make_index_sequence<65>{}))) > 0);
#endif
using Domain = GoapDomain<Facts, GoapList<S>, Goals, A, limits>;
namespace compiled {
miyako::compile_goap<Domain>!();
}
int main() {}
