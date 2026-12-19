export module mojo.campaign;

export namespace mojo::campaign {
// LoadLevel and UpdateGameLogic. The twelfth group is multiplayer. World 11 is Golf.
inline constexpr unsigned worlds = 10, regular = 11, count = (worlds - 1) * regular + 1;
constexpr unsigned stages(unsigned world) noexcept {
    return world == worlds ? 1u : world && world < worlds ? regular : 0u;
}
constexpr bool valid(unsigned world, unsigned stage) noexcept { return stage && stage <= stages(world); }
constexpr unsigned index(unsigned world, unsigned stage) noexcept {
    return valid(world, stage) ? (world - 1) * regular + stage - 1 : count;
}
inline constexpr unsigned golf_world = 11, holes = 18, boards = count + holes;
constexpr bool golf(unsigned i) noexcept { return i >= count && i < boards; }
constexpr bool playable(unsigned w,unsigned n) noexcept {
    return valid(w,n) || (w == golf_world && n && n <= holes);
}
constexpr unsigned board_index(unsigned w,unsigned n) noexcept {
    return playable(w,n) ? (w == golf_world ? count+n-1 : index(w,n)) : boards;
}
constexpr unsigned world(unsigned i) noexcept { return golf(i) ? golf_world : i / regular + 1; }
constexpr unsigned number(unsigned i) noexcept { return golf(i) ? i-count+1 : i % regular + 1; }
}
