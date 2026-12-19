export module mojo.tool_args;
import std;
import mojo.assets;
import mojo.campaign;

export namespace mojo_checks {
bool number(std::wstring_view text, unsigned &n) {
    if (text.empty() || text.size() > 5)
        return false;
    n = 0;
    for (auto c : text) {
        if (c < L'0' || c > L'9')
            return false;
        n = n * 10 + unsigned(c - L'0');
    }
    return true;
}
std::optional<mojo::assets::StageId> stage_id(std::wstring_view world, std::wstring_view stage) {
    mojo::assets::StageId id{};
    if (!number(world, id.world) || !number(stage, id.number) || !mojo::assets::stage_id(id.world, id.number))
        return {};
    return id;
}
std::optional<unsigned> board_index(std::wstring_view world, std::wstring_view stage) {
    unsigned w{}, n{};
    if (!number(world, w) || !number(stage, n) || !mojo::campaign::playable(w, n))
        return {};
    return mojo::campaign::board_index(w, n);
}
}
