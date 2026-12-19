export module mojo.input;
import std;
import sunna;
import hoshino;

export namespace mojo {
namespace pad {
inline constexpr unsigned select = 1u, start = 8u, up = 16u, right = 32u, down = 64u, left = 128u,
                          l1 = 1024u, r1 = 2048u, triangle = 4096u, circle = 8192u, cross = 16384u;
inline constexpr unsigned vertical = up | down, horizontal = left | right, dpad = vertical | horizontal;
}
namespace cue {
inline constexpr unsigned bump = 3501, shatter = 3503, equip = 3506, diode = 3513, fall = 3514,
                          final_blocks = 3515, clear = 3516, key_get = 3517, lock_open = 3518,
                          need_key = 3524, need_yellow = 3525, has_key = 3526, turbo = 3527,
                          brake = 3528, portal = 3530, shield_block = 3534, pair_hit = 3543,
                          move = 3547, confirm = 3548, swing_hard = 3549, swing_mid = 3550,
                          swing_soft = 3551, hole_in = 3552, golf_floor = 3553, golf_wall = 3554,
                          tee_right = 3555, tee_left = 3556, tee_set = 3557,
                          ball_one = 3558, ball_two = 3560, ball_three = 3559, upgrade = 3561,
                          award_red = 3564, award_green = 3565, award_blue = 3562, award_yellow = 3563,
                          award_none = 3566, target_missed = 3567,
                          music_preview = 3568;
}

using keyboard_mask = hoshino::bitset<256>;
inline constexpr unsigned tick_rate = 60;
// Pause choices also identify direct pointer actions. Infuser colors retain IDs 9..12.
namespace pause_menu {
inline constexpr std::string_view labels[]{"RESUME","LOAD","SAVE","DELETE","OPTIONS","RETRY","QUIT"};
inline constexpr unsigned count=std::size(labels),retry=count-2,quit=count-1;
// Co-op deviation: online Golf has no save or retry; the host keeps Options.
constexpr bool available(unsigned row,bool online,bool golf=false) noexcept {
    return row<count && (!online || (row!=1 && row!=3 &&
        (!golf || row==0 || row==4 || row==quit)));
}
constexpr unsigned next(unsigned row,bool up,bool online,bool golf=false) noexcept {
    do row=(row+(up?count-1:1))%count;while(!available(row,online,golf));
    return row;
}
}
struct [[=sunna::wire{}, =hoshino::packed{28,4}]] input_packet {
    std::uint32_t held{}, pressed{}, released{};
    std::array<std::uint8_t, 4> axes{128, 128, 128, 128};
    // PC deviation: signed hundredths of a degree and native wheel units.
    // Direct rows 1..7 are pause choices, 9..12 are earned infuser colors.
    int look_x{}, look_y{};
    short wheel{};
    unsigned char direct{}, cancel_swing{};
    constexpr bool valid() const noexcept {
        return !((held|pressed|released)>>16) && look_x>=-3600000 && look_x<=3600000 &&
            look_y>=-3600000 && look_y<=3600000 && direct<=12 && cancel_swing<=1;
    }
    constexpr void accumulate(input_packet next) noexcept {
        next.pressed |= pressed;
        next.released |= released;
        next.look_x=std::clamp(look_x+next.look_x,-3600000,3600000);
        next.look_y=std::clamp(look_y+next.look_y,-3600000,3600000);
        next.wheel=short(std::clamp(wheel+next.wheel,-32768,32767));
        // A later hover must not retarget a release already queued for this tick.
        if(!next.direct || (direct && ((pressed|released)&pad::cross))) next.direct=direct;
        next.cancel_swing|=cancel_swing;
        *this=next;
    }
    constexpr input_packet held_only() const noexcept {
        auto copy = *this;
        copy.pressed = copy.released = 0;
        copy.look_x=copy.look_y=copy.wheel=copy.direct=copy.cancel_swing=0;
        return copy;
    }
    bool operator==(const input_packet &) const = default;
};
struct input_policy {
    using input = input_packet;
    static constexpr unsigned input_contract = 2;
    static constexpr input continue_input(input p) noexcept { return p.held_only(); }
};
// PC deviation: resolve actions before merging with the unmodified PS2 pad.
enum class context { play, menu, retry, pause, infuser, ball, dialogue, tee, swing, card, golf_pause, movie };
namespace pc {
enum action : unsigned { infusers=pad::select, pause=pad::start, up=pad::up, right=pad::right, down=pad::down, left=pad::left,
    zoom_in=pad::l1, zoom_out=pad::r1, ball=pad::triangle, brake=pad::circle, boost=pad::cross,
    accept=boost, back=brake, scorecard=ball };
constexpr bool playing(context c) noexcept {return c==context::play || c==context::swing;}
constexpr unsigned cancel(context c) noexcept {
    return c==context::pause || c==context::retry ? ball : c==context::golf_pause ? pause : back;
}
using keyboard=keyboard_mask;
[[=hoshino::hot]] constexpr input_packet merge(input_packet pad,const keyboard &keys,unsigned prior,context c=context::play) noexcept {
    auto bind=[&](unsigned key,unsigned mask) {if(keys.test(key)) pad.held|=mask;};
    auto stick=[&](unsigned i,unsigned l,unsigned r,unsigned u,unsigned d) {
        if(!keys.test(l) && !keys.test(r) && !keys.test(u) && !keys.test(d)) return;
        auto axis=[](bool neg,bool pos)->std::uint8_t{return neg==pos?128:neg?0:255;};
        pad.axes[i]=axis(keys.test(l),keys.test(r));
        pad.axes[i+1]=axis(keys.test(u),keys.test(d));
    };
    if(playing(c)) {
        if(c==context::play) {
            bind(32,boost);bind('Q',brake);bind('F',infusers);bind('R',ball);
        } else bind(9,scorecard);
        bind(27,pause);bind(33,zoom_in);bind(34,zoom_out);
        stick(0,'A','D','W','S');stick(2,37,39,38,40);
    } else {
        bind(13,accept);
        if(c==context::menu) bind(9,keys.test(16) || keys.test(160) || keys.test(161)?zoom_in:zoom_out);
        if(c==context::infuser) bind('E',accept);
        if(c==context::card || c==context::tee) bind(9,scorecard);
        if(c==context::golf_pause) bind(9,scorecard|pause);
        if(c!=context::dialogue && c!=context::movie) {
            bind(27,c==context::tee?unsigned(pause):cancel(c));
            bind('A',left);bind(37,left);bind('D',right);bind(39,right);
            bind('W',up);bind(38,up);bind('S',down);bind(40,down);
        }
    }
    pad.pressed=pad.held&~prior;
    pad.released=prior&~pad.held;
    return pad;
}
// PC deviation: render and pick in the same logical canvas (mojo.ui's pc::interface). Each
// region belongs to one visible page. Rebuilding a page invalidates old presses.
enum class command { choose, previous, next, dismiss, lobby_action, campaign_slot, card, quit, adjust, tab, slider, apply, pick, scrollbar };
// One raw count at sensitivity ten equals ten hundredths of a degree.
[[=hoshino::hot]] constexpr void motion(input_packet &p,int x,int y,int wheel,int sensitivity,bool inverted) noexcept {
    auto add=[&](int prior,int counts,int scale) {
        return int(std::clamp(prior+std::int64_t(counts)*scale,std::int64_t(-3600000),std::int64_t(3600000)));
    };
    p.look_x=add(p.look_x,x,sensitivity);
    p.look_y=add(p.look_y,y,inverted?-sensitivity:sensitivity);
    p.wheel=short(std::clamp(int(p.wheel)+wheel,-32768,32767));
}
}
using pc::merge;
}
