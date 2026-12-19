export module mojo.preview_scenes;
import std;

namespace mojo::render {
export struct scene_info {
    bool wide{}, idle_warmup{};
};
export enum class preview_scene {
    debug [[=scene_info{true, true}]],
    wide [[=scene_info{true, true}]],
    aa [[=scene_info{true,true}]],
    ssaa [[=scene_info{true,true}]],
    msaa [[=scene_info{true,true}]],
    key_pickup [[=scene_info{true,true}]],
    key_use [[=scene_info{true,true}]],
    scaled [[=scene_info{true,true}]],
    files [[=scene_info{}]],
    options [[=scene_info{false, true}]],
    options_graphics [[=scene_info{false,true}]],
    options_audio [[=scene_info{false,true}]],
    options_gameplay [[=scene_info{false,true}]],
    options_device [[=scene_info{false,true}]],
    options_mode [[=scene_info{false,true}]],
    options_resolution [[=scene_info{false,true}]],
    options_rate [[=scene_info{false,true}]],
    options_aa [[=scene_info{false,true}]],
    options_output [[=scene_info{false,true}]],
    options_confirm [[=scene_info{false,true}]],
    infuser [[=scene_info{}]],
    infuser_select [[=scene_info{false, true}]],
    change [[=scene_info{}]],
    title [[=scene_info{}]],
    world_entry [[=scene_info{}]],
    stage_entry [[=scene_info{}]],
    approach [[=scene_info{}]],
    help [[=scene_info{}]],
    stage_idle [[=scene_info{false, true}]],
    retry [[=scene_info{}]],
    retry_wipe [[=scene_info{}]],
    game_over [[=scene_info{}]],
    block_break [[=scene_info{}]],
    pause [[=scene_info{false, true}]],
    pause_host [[=scene_info{false,true}]],
    pause_guest [[=scene_info{false,true}]],
    quit [[=scene_info{false,true}]],
    ball_select [[=scene_info{false,true}]],
    overwrite [[=scene_info{}]],
    delete_file [[=scene_info{}]],
    golf_setup [[=scene_info{}]],
    golf_tee [[=scene_info{}]],
    golf_pause [[=scene_info{}]],
    golf_card [[=scene_info{}]],
    golf_swing [[=scene_info{}]],
    transport [[=scene_info{false, true}]],
    complete [[=scene_info{false, true}]],
    reward [[=scene_info{false, true}]],
    records [[=scene_info{false, true}]],
    lobby_host [[=scene_info{}]],
    lobby_empty [[=scene_info{}]],
    lobby_registering [[=scene_info{}]],
    lobby_waiting [[=scene_info{}]],
    lobby_ready [[=scene_info{}]],
    lobby_join [[=scene_info{}]],
    lobby_connecting [[=scene_info{}]],
    lobby_admitted [[=scene_info{}]],
    lobby_error [[=scene_info{}]],
    lobby_failed [[=scene_info{}]],

};
export constexpr bool options_preview(preview_scene mode) noexcept {
    return mode>=preview_scene::options && mode<=preview_scene::options_confirm;
}
export constexpr bool lobby_preview(preview_scene mode) noexcept {
    return mode>=preview_scene::lobby_host && mode<=preview_scene::lobby_failed;
}
export struct preview_size {unsigned width,height;};
export struct size_entry { std::string_view name; preview_size extent; };
export inline constexpr size_entry preview_sizes[]{
    {"480p",{640,480}}, {"720p",{1280,720}}, {"1080p",{1920,1080}}, {"1200p",{1920,1200}},
    {"1440p",{2560,1440}}, {"4k",{3840,2160}}, {"ultrawide",{3440,1440}}, {"odd",{1365,767}}
};
export constexpr std::optional<preview_size> lobby_size(std::wstring_view name) noexcept {
    for (auto &entry : preview_sizes)
        if (std::ranges::equal(name,entry.name)) return entry.extent;
    return {};
}
export struct preview_entry {
    preview_scene mode;
    std::string_view name;
    scene_info settings;
};
export inline constexpr auto preview_entries = [] consteval {
    using namespace std::meta;
    constexpr auto entries = std::define_static_array(enumerators_of(^^preview_scene));
    std::array<preview_entry, entries.size()> result{};
    for (auto item : entries) {
        auto mode = extract<preview_scene>(item);
        std::string name(identifier_of(item));
        std::ranges::replace(name, '_', '-');
        auto settings = extract<scene_info>(annotations_of_with_type(item, ^^scene_info).front());
        result[unsigned(mode)] = {mode, std::define_static_string(name), settings};
    }
    return result;
}();
export constexpr std::optional<preview_scene> parse_preview_scene(std::string_view name) noexcept {
    for (auto entry : preview_entries)
        if (entry.name == name) return entry.mode;
    return std::nullopt;
}
}
