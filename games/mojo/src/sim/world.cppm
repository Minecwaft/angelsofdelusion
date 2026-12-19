export module mojo.step:world;
import std;
export import mojo.campaign;
import sunna;
import hoshino;
import norma;
import mojo.input;
import mojo.assets;
import mojo.stage;
import ibuki;


export namespace mojo::sim {
using stage::CollisionGeometry;
using stage::point;
using ibuki::dot;
using ibuki::squared;
// AddBlockActor 272e20 colors. Grid kinds 1-5 store color + 1 and kind 14 is AddBarrierActor.
enum block_color : unsigned char { red, green, blue, yellow, ice };
inline constexpr unsigned colors = 5, barrier = 14, max_elements = stage::StageLayout::element_limit, max_blocks = max_elements,
                          playable_stages = campaign::boards;
static_assert(max_elements<=256);
// BreakBlockActor 273870 cues: breaking a block of the marble's color (or any block once
// gFinalBlocks is set) and bouncing off a block of another color. Barriers use 3501.
consteval auto block_cues(unsigned short stage::element_trait::*field) {
    std::array<unsigned, colors> result{};
    for (auto &spec : stage::element_traits)
        if (spec.actor_type == 2) result[spec.color] = spec.*field;
    return result;
}
inline constexpr auto break_cue = block_cues(&stage::element_trait::cue);
inline constexpr auto bump_cue = block_cues(&stage::element_trait::bump);
constexpr unsigned infuser_pickup_cue(unsigned color) noexcept {
    return color < 4 ? stage::traits_of(unsigned(stage::element_kind::red_star) + color).cue : 0;
}
constexpr unsigned bonus_bit_for(unsigned color) noexcept {
    return match (color) -> unsigned {
        case 0 => 1u;
        case 1 => 8u;
        case 2 => 2u;
        case 3 => 4u;
        case _ => 0u;
    };
}
constexpr unsigned infuser_award_cue(unsigned color) noexcept {
    return match (color) -> unsigned {
        case 0 => cue::award_red;
        case 1 => cue::award_green;
        case 2 => cue::award_blue;
        case 3 => cue::award_yellow;
        case _ => cue::award_none;
    };
}
constexpr bool is_block_kind(unsigned kind) noexcept { return stage::traits_of(kind).actor_type == 2; }
constexpr bool is_infuser_kind(unsigned kind) noexcept { return stage::traits_of(kind).actor_type == 16; }
// DrawBlockActorModel 275a20 scales by 0.85 and DrawIceBlockActorModel 275780 by 0.65.
// Count the impact draw and the first draw at or below 0.1 when computing disposal.
constexpr unsigned dispose_frame(unsigned color) noexcept {
    float scale = 1, factor = color == ice ? .65f : .85f;
    unsigned frame = 2;
    for (; scale > .1f; ++frame)
        scale *= factor;
    return frame;
}
static_assert(dispose_frame(red) == 17 && dispose_frame(ice) == 8);
// HandleFileControls 279610 reads 48-byte records with float axes and a signed -1 terminator.
// EE pointer 293AB8 is 502 records into 3618. The stage clock includes the wipe.
inline constexpr unsigned title_checkpoint=502;
struct recorded_control {
    float x{}, y{};
    unsigned held{};
};
inline norma::result<std::vector<recorded_control>> title_controls(std::span<const std::byte> data) {
    constexpr unsigned stride=48;
    if (data.size()<2*stride || data.size()%stride || data.size()>stride*10000 ||
        hoshino::load_le<int>(data,data.size()-stride)!=-1)
        return norma::fail(norma::error_code::invalid_extent,norma::operation::decode);
    std::vector<recorded_control> frames;
    frames.reserve(data.size()/stride-1);
    struct row {
        [[=hoshino::at{0}]] int marker;
        [[=hoshino::at{4}]] std::uint16_t keys;
        [[=hoshino::at{8}]] float x;
        float y;
    };
    for (unsigned at=0;at+stride<data.size();at+=stride) {
        auto [marker,keys,x,y]=norma::cursor(data.subspan(at,stride)).record<row>()??;
        if (marker!=0 || !std::isfinite(x) || !std::isfinite(y) ||
            std::abs(x)>1.001f || std::abs(y)>1.001f)
            return norma::fail(norma::error_code::invalid_record,norma::operation::decode,at);
        frames.push_back({x,y,unsigned(keys&6)<<12});
    }
    return frames;
}
struct board {
    stage::table<stage::StageDefinition> stages{1};
    CollisionGeometry block, wall;
    stage::table<recorded_control> recording;
    // The disc audit also visits the original multiplayer groups in this
    // verified pass. Keep their layouts out of the playable campaign.
    using arenas = std::array<stage::StageLayout,campaign::worlds-1>;
    // The optional title is published only after the entire verified batch succeeds.
    static norma::result<board> open(assets::DiscAssetSource &src, board *title=nullptr, arenas *extra=nullptr, hoshino::executor *jobs=nullptr) {
        auto shared = src.load({3015,3016}, 1u << 20)??;
        auto get = [&](unsigned id) -> norma::result<CollisionGeometry> {
            return CollisionGeometry::parse(shared.read({id},44)??);
        };
        board b{{}, get(3015)??, get(3016)??};
        constexpr auto catalog = [] {
            std::array<assets::StageId, campaign::boards+std::tuple_size_v<arenas>> stages{};
            for (unsigned i = 0; i < campaign::boards; ++i)
                stages[i] = {campaign::world(i), campaign::number(i)};
            for (unsigned i=campaign::boards;i<stages.size();++i)
                stages[i]={1+i-campaign::boards,campaign::regular+1};
            return stages;
        }();
        b.stages.resize(campaign::boards);
        auto ids=std::span(catalog).first(extra ? catalog.size() : campaign::boards);
        std::optional<stage::StageDefinition> demo;
        auto executable=src.visit_boards(ids, title!=nullptr, jobs, [&](assets::StageId stage_id, const assets::StageAssets &s) -> norma::result<void> {
            auto [world, n] = stage_id;
            if (extra && world && world<campaign::worlds && n==campaign::regular+1) {
                (*extra)[world-1]=stage::StageLayout::decode(s)??;
                return {};
            }
            auto def = stage::StageDefinition::decode(s)??;
            auto &l = def.layout;
            if(!world) {
                // LoadLevel 240b4c overrides the group 52 camera on the title.
                l.yaw=195;
                l.pitch=138;
                l.zoom=1500;
                demo.emplace(std::move(def));
                return {};
            }
            if (s.group != assets::stage_id(world, n) ||
                (world != campaign::golf_world && (!l.health || l.health > 3600 || !l.target)))
                return norma::fail(norma::error_code::invalid_record, norma::operation::decode, n);
            bool any_target = std::ranges::any_of(l.elements, [](auto &k) { return is_block_kind(k.kind); });
            if (!any_target && world != campaign::golf_world)
                return norma::fail(norma::error_code::invalid_record, norma::operation::decode, n);
            b.stages[campaign::board_index(world,n)]=std::move(def);
            return {};
        })??;
        // LoadStageScreenResources 263970 uses eleven slots per world, even World 10.
        // Co-op deviation: both peers use the disc boards at 28c360 and help pointers at 28c400.
        auto elf=norma::elf32::open(executable)??;
        auto exe=executable.materialize(1u<<20)??;
        auto numbers=elf.file_offset(0x28c360)??, strings=elf.file_offset(0x28c400)??;
        if(strings<numbers || exe.size()<strings+(strings-numbers))
            return norma::fail(norma::error_code::invalid_extent,norma::operation::decode);
        for(unsigned i=0;i<campaign::boards;++i) {
            auto [world,number]=catalog[i];
            auto key=(world-1)*campaign::regular+number;
            for(norma::size j=0;j<strings-numbers;j+=4) {
                if(hoshino::load_le<unsigned>(exe,numbers+j)!=key) continue;
                auto offset=elf.file_offset(hoshino::load_le<unsigned>(exe,strings+j))??;
                if(offset>=exe.size())
                    return norma::fail(norma::error_code::invalid_extent,norma::operation::decode);
                auto text=norma::text_view(std::span(exe).subspan(offset));
                auto end=text.find(char{});
                if(end>255) return norma::fail(norma::error_code::invalid_header,norma::operation::decode);
                text=text.substr(0,end);
                if(text.find_first_not_of(" \r\n\t")!=text.npos) b.stages[i].help=text;
                break;
            }
        }
        if(title) {
            auto arena=src.load({3618})??;
            auto controls=title_controls(arena.read({3618})??)??;
            board next{{},b.block,b.wall,std::move(controls)};
            next.stages.push_back(std::move(*demo));
            *title=std::move(next);
        }
        return b;
    }
};
enum class phase : unsigned char {
    playing,
    paused,
    confirm,
    complete,
    advance,
    quit,
    title,
    quitting,
    closing,
    retry_close,
    retry_open,
    opening,
    world_in,
    world_hold,
    world_out,
    world_skip,
    stage_in,
    stage_hold,
    approach,
    help,
    game_over,
    infuser_select, ball_select, world_complete, game_complete, golf_setup, golf_card, golf_finish
};
constexpr bool flyby(phase p) noexcept { return p >= phase::retry_open && p <= phase::approach; }
constexpr bool title_scene(phase p) noexcept { return p == phase::title || p == phase::closing || p == phase::golf_setup; }
using element_mask = hoshino::bitset<256>;
static_assert(sizeof(element_mask) == 32 && sunna::wire_type<element_mask>);
// ReduceHealthMeter 260410 and DrawSPHUD 2605d0. Energy records
// depletion, which carries across stages independently of the stage clock.
struct [[=sunna::wire{}]] [[gnu::explicit_padding, gnu::size_le(64), gnu::align_eq(64)]] alignas(64) energy_state {
    static constexpr unsigned capacity = 420000, last_frame = 25;
    unsigned spent{}, entry_spent{};
    int game_y = -10, over_y = 490;
    float game_speed{}, over_speed{};
    unsigned delay{};
    unsigned shattered{};
    unsigned limit{capacity};
    bool operator==(const energy_state &) const = default;
    unsigned frame() const noexcept { return last_frame - std::min(last_frame, spent / (limit / last_frame)); }
    bool drain(unsigned delta) noexcept {
        spent += std::min(delta, limit - spent);
        return spent == limit;
    }
    // UpdateGameOver 25d610 counts half units whenever truncated GAME
    // velocity is zero. This includes the turning points of early bounces.
    bool animate() noexcept {
        if (delay <= 160) {
            game_speed = std::min(15.f, game_speed + 1);
            over_speed = std::min(15.f, over_speed + 1);
            game_y += int(game_speed);
            over_y -= int(over_speed);
            if (game_y > 170) {
                game_y = 170;
                game_speed *= -.6f;
            }
            if (over_y < 270) {
                over_y = 270;
                over_speed *= -.6f;
            }
            if (int(game_speed) == 0)
                ++delay;
            return false;
        }
        game_speed = std::max(-15.f, game_speed - 1);
        over_speed = std::max(-15.f, over_speed - 1);
        game_y = std::max(-100, game_y + int(game_speed));
        over_y = std::min(500, over_y - int(over_speed));
        return game_y == -100 && over_y == 500;
    }
};
// PC deviation: advance DrawStageCompleteAnimation 2469b0 and UpdateStageCompleteMessage 25c720
// once per rollback tick so presentation rate cannot change the result.
enum class result_step : unsigned char { transport, arrival, reward, departure, times, finished, wipe };
struct [[=sunna::wire{}]] [[gnu::explicit_padding, gnu::size_le(64), gnu::align_eq(64)]] alignas(64) completion {
    [[=sunna::local]] std::array<unsigned, 3> records{};
    unsigned age{};
    float scale{.7f}, beam{};
    int stage_x{640}, stage_y{142}, complete_x{-10}, complete_y{242};
    float stage_speed{}, complete_speed{};
    unsigned delay{}, bonus{};
    result_step step{};
    [[=sunna::local]] unsigned char rank{3}, flash{};
    unsigned char award{4};
    bool operator==(const completion &) const = default;

    // UpdateBestTimes 256010 skips equal entries. Zero is the native empty slot.
    void insert(unsigned ms) noexcept {
        rank = 0;
        while (rank < 3 && records[rank] && records[rank] <= ms)
            ++rank;
        if (rank < 3) {
            for (unsigned i = 2; i > rank; --i)
                records[i] = records[i - 1];
            records[rank] = ms;
        }
    }
    // `target` is gStageTargetTime in milliseconds.
    unsigned settle(unsigned ms, unsigned target = 10000,
                    std::array<unsigned char, 4> order = {0, 2, 3, 1},
                    bool is_bonus = false, bool bonus_cleared = false) noexcept {
        if (!is_bonus)
            insert(ms);
        else
            rank = 3;
        stage_speed = complete_speed = 0;
        step = result_step::departure;
        if (is_bonus ? !bonus_cleared : ms > target)
            return 0;
        step = result_step::reward;
        for (unsigned char c : order) {
            unsigned bit = bonus_bit_for(c);
            if (bit && !(bonus & bit)) {
                bonus |= bit;
                award = c;
                return infuser_award_cue(c);
            }
        }
        award = 4;
        return cue::award_none;
    }
};
// gBlockCount, gFinalBlocks and the marble's color (ball +5), infuser transition, bonus selector, and held key.
struct [[=sunna::wire{}]] [[gnu::explicit_padding, gnu::size_le(64), gnu::align_eq(64)]] alignas(64) objectives {
    std::array<unsigned char, colors> count{};
    unsigned char stage{}, final_blocks{}, is_bonus{}, bonus_cleared{}, held_key{}, target_missed{}, key_hud_mode{};
    float key_hud_t{}, key_yaw{}, key_pulse_rate{}, key_scale{1.f};
    [[=sunna::local]] unsigned char bonus_cursor{};
    unsigned left() const noexcept { return count[0] + count[1] + count[2] + count[3] + count[4]; }
    bool operator==(const objectives &) const = default;
};
// Wrong-color pulse of DrawBlockActorModel and DrawIceBlockActorModel states 3-5: shrink by
// 0.95 to 0.8, grow by 1.95 to 1 or more, then shrink by 0.95 back to 1.
struct [[=sunna::wire{}]] alignas(64) pulses {
    std::array<unsigned char, max_elements> state{};
    [[=sunna::baseline_xor{std::bit_cast<unsigned>(1.f)}]] std::array<float, max_elements> scale{};
    bool operator==(const pulses &) const = default;
    void advance() noexcept {
        for (unsigned i = 0; i < max_elements; ++i) {
            if (!state[i])
                continue;
            auto &s = scale[i];
            match (state[i]) {
                case 3 => {
                    if (s <= .8f)
                        state[i] = 4;
                    else
                        s *= .95f;
                }
                case 4 => {
                    if (s >= 1.f)
                        state[i] = 5;
                    else
                        s *= 1.95f;
                }
                case 5 => {
                    if (s <= 1.f) {
                        s = 1;
                        state[i] = 0;
                    } else
                        s *= .95f;
                }
                case _ => {}
            }
        }
    }
};
using stage::effect;
struct [[=sunna::wire{}]] enemy_motion {
    point position{}, velocity{};
    unsigned returning{}, age{};
    std::array<float,4> roll{0,0,0,1};
    bool operator==(const enemy_motion &) const = default;
};
struct [[=sunna::wire{}]] platform_motion {
    point position{}, delta{};
    float fraction{};
    unsigned node{};
    bool operator==(const platform_motion &) const = default;
};
struct [[=sunna::wire{}]] [[gnu::explicit_padding, gnu::size_le(64), gnu::align_eq(64)]] alignas(64) modifiers {
    unsigned bonus{}, actor_ticks{}, award{}, elapsed{};
    [[=sunna::local]] unsigned world_ms{}, total_ms{};
    bool operator==(const modifiers &) const = default;
};
static_assert(sizeof(enemy_motion)==48 && sizeof(platform_motion)==32);
// UpdateGolfLogic keeps one score per hole per player. The active player
// uses the normal marble and camera. Other players remain on the course.
struct [[=sunna::wire{}]] golf_round {
    static constexpr unsigned par[]{2,2,2,2,3,2,3,2,2,2,2,2,3,2,2,2,2,3};
    std::array<std::array<unsigned char,4>,campaign::holes> scores{};
    std::array<point,4> positions{}, velocities{}, lie{};
    std::array<unsigned char,16> cooldown{};
    unsigned supported{}, dropped{};

    std::array<unsigned,4> strokes{};
    unsigned players{1}, player{}, tee{}, idle{}, moving{}, placed{}, notice{}, page{};
    unsigned holed{}, penalty{}, paused{};
    float aim{.5f};
    float power{}, meter{};
    unsigned total(unsigned p, unsigned first=0, unsigned last=campaign::holes) const noexcept {
        unsigned n=0;
        for (unsigned i=first; i<last; ++i) n += scores[i][p];
        return n;
    }
    bool operator==(const golf_round &) const = default;
};
static_assert(sizeof(golf_round)==312);
struct [[=sunna::wire{}]] [[gnu::explicit_padding, gnu::size_le(140), gnu::align_eq(4)]] marble_state {
    point position{}, velocity{};
    float heading{}, speed{}, used{}, delay{};
    std::array<float,4> roll{0,0,0,1};
    float blend{};
    unsigned char boosted{}, braking{}, grounded{}, block_top{};
    enum class transit : unsigned { ready, departing, arriving, wait_exit };
    transit travel{};
    unsigned endpoint{};
    std::array<float,2> portal_phase{1.f,1.f};
    float entry_turbo{}, origin_z{};
    effect active{};
    unsigned diode_phase{}, diode{}, respawn{};
    float size{1.f};
    unsigned sequence{1}, riding{}, selected{};
    float orbit_radius{28.49f}, center_alpha{11.52f}, spark_alpha{128.f};
    unsigned char color{}, pending_color{}, color_phase{}, color_changing{}, trail{}, trail_ticks{};
    unsigned effective_color() const noexcept { return color_changing ? pending_color : color; }
    bool traveling() const noexcept { return travel == transit::departing || travel == transit::arriving; }
    bool operator==(const marble_state &) const = default;
    void load(marble_state &w) const noexcept { w=*this; }
    void save(const marble_state &w) noexcept { *this=w; }
};
static_assert(sizeof(marble_state)==140);
struct [[=sunna::wire{}, =sunna::local]] camera_state {
    float yaw{}, pitch{}, zoom{}, entry_pitch{}, entry_zoom{};
    point follow{}, previous{};
    float approach_yaw{};
    bool operator==(const camera_state &) const = default;
};
static_assert(sizeof(camera_state)==48);
struct [[=sunna::wire{}]] [[gnu::explicit_padding, gnu::size_le(3840), gnu::align_eq(64)]] alignas(64) board_state {
    element_mask broken{};
    unsigned tick{}, ms{};
    unsigned char skip_help{}, record_page{};
    phase flow{};
    unsigned char entry_ticks{};
    // 0 means no animation. 1 is the impact frame, 2..16 are shrinking.
    alignas(64) std::array<unsigned char, max_elements> breaking{};
    energy_state energy{};
    completion result{};
    objectives goal{};
    pulses pulse{};
    modifiers mods{};
    std::array<enemy_motion,32> enemies{};
    std::array<platform_motion,4> lifts{};
    golf_round golf{};
    bool has(const marble_state &ball, unsigned bit) const noexcept {
        auto selected = ball.selected;
        return selected && (mods.bonus & bit) && ((16u << (3*(selected-1)))*6u & bit);
    }
    bool operator==(const board_state &) const = default;
};
struct [[=sunna::wire{}]] [[gnu::explicit_padding, gnu::size_le(4096), gnu::align_eq(64)]] alignas(64) World : board_state, marble_state, camera_state {
    [[=sunna::local]] unsigned unlocked{}, golf_award{};
    [[=sunna::local]] std::uint16_t prior{};
    [[=sunna::local]] unsigned char selection{};
    bool hidden() const noexcept { return respawn || energy.shattered || travel == transit::departing; }
    bool has(unsigned bit) const noexcept { return board_state::has(*this,bit); }
    bool operator==(const World &) const = default;
};
static_assert(sizeof(World) == 4096 && std::is_trivially_copyable_v<World>);
inline const stage::StageDefinition &level(const board &b, const board_state &w) noexcept pre(w.goal.stage < b.stages.size()) {
    return b.stages[w.goal.stage];
}
inline World start(const board &b, unsigned index = 0) noexcept pre(index < b.stages.size()) {
    const auto &l = b.stages[index].layout;
    // LoadGridResource 241a90 initializes pitch and distance on stage one or save load.
    const auto &camera = campaign::golf(index) ? l : b.stages[index - index%campaign::regular].layout;
    World w{.goal = {.stage = static_cast<unsigned char>(index)}, .position = l.initial,
            .yaw = l.yaw, .pitch = camera.pitch, .zoom = camera.zoom,
            .entry_pitch = camera.pitch, .entry_zoom = camera.zoom, .follow = l.initial, .previous = l.initial};
    if (l.health) w.energy.limit = 1000 * l.health;
    for (unsigned i=0;i<l.platforms.size();++i)
        w.lifts[i].position = l.platforms[i].nodes[0];
    for (auto &e : l.elements) {
        if (is_block_kind(e.kind)) ++w.goal.count[stage::traits_of(e.kind).color];
        else if (stage::enemy_kind(e.kind)) {
            auto &enemy = w.enemies[e.enemy_index];
            enemy.position = e.center;
            if (e.kind==23) enemy.velocity.x = l.enemy_speed;
            if (e.kind==24) enemy.velocity.y = l.enemy_speed;
        }
    }
    if (campaign::golf(index)) w.golf.positions[0] = l.initial;
    bool colored = w.goal.count[red] || w.goal.count[green] || w.goal.count[blue] || w.goal.count[yellow];
    if (!colored && w.goal.count[ice]) {
        w.goal.is_bonus = true;
        w.goal.final_blocks = true;
        w.ms = l.target * 1000;
    }
    for (auto &p : w.pulse.scale)
        p = 1;
    return w;
}
// Co-op deviation: replicate confirmed cues only. Derive break counts from destroyed and play impacts at the ball.
struct [[=sunna::wire{}]] [[gnu::explicit_padding, gnu::size_le(96), gnu::align_eq(8)]] TickEvents {
    element_mask destroyed{};
    std::uint16_t sound{}, action_sound{}, impact_sound{}, infuser_sound{};
    // Every immediate SoundPlayResource of one update plays, in call order. The first fills
    // `action_sound` and the rest queue here (a boost into a key plays 3527 and 3517).
    std::array<std::uint16_t, 6> queued{};
    // ApplyBrake 279e8c emits one brake spark per call from the pre-move center, the current
    // heading and the cached speed. The first held update calls it twice.
    point brake_center{};
    float brake_heading{}, brake_speed{};
    // The actor of the last collision response (26 wall, 27 floor).
    std::uint8_t contact{};
    std::uint8_t fell{}, cleared{}, restarted{};
    // DisposeBlockActor 275d00: 3515 when the last colored block goes (gFinalBlocks) and 3516
    // with `cleared` when no block is left.
    std::uint8_t final_blocks{}, next_stage{};
    // Co-op deviation: distinguish moving sounds from identical pickup IDs.
    std::uint8_t moving_actions{}, portal_sound{}, queued_count{};
    std::uint8_t brake_sound{}, shatter{}, ranked{}, target_sound{}, portal_burst{}, relocated{};
    // MoveBallActor 24f59c/24f6b4 starts an impact spark burst in the branch that plays the wall
    // or floor impact cue. Block impacts play the block record's cue without particles.
    std::uint8_t impact{};
    unsigned char brake_sparks{};
    // UpdateGameLogic clears the five turbo particle records when the trail expires.
    std::uint8_t turbo_cleared{};
    // Co-op deviation: one bit per partner keeps simultaneous Golf contacts
    // separate from wall and block sounds on the same tick.
    std::uint8_t pair_hits{};
    void play(unsigned id,bool moving=false) noexcept {
        if (!id)
            return;
        if (moving) moving_actions |= 1u << (action_sound ? queued_count+1 : 0);
        if (!action_sound)
            action_sound = std::uint16_t(id);
        else if (queued_count < queued.size())
            queued[queued_count++] = std::uint16_t(id);
    }
    bool operator==(const TickEvents &) const = default;
};
static_assert(sizeof(TickEvents) == 96);
// BreakBlockActor's per-color break count for one tick: the destroyed block-style elements.
// Keys, locks and pickups set `destroyed` without breaking a block.
inline bool breaks_block(const stage::StageLayout &l, unsigned slot, unsigned color) noexcept {
    if (slot >= l.elements.size()) return false;
    auto &t = stage::traits_of(l.elements[slot].kind_enum());
    return t.render == stage::render_style::block && t.color == color;
}
inline unsigned broken_blocks(const TickEvents &e, const stage::StageLayout &l, unsigned color) noexcept {
    unsigned n = 0;
    e.destroyed.for_each([&](unsigned k) noexcept { n += breaks_block(l, k, color); });
    return n;
}
}
