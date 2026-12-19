export module mojo.save;
import std;
import mojo.campaign;
import hoshino;
import hoshino.settings;

export namespace mojo::save {
namespace fs = std::filesystem;
using hoshino::result;
// SaveOyGameFile (2550a0) stores stage-start parameters. Never serialize
// the live marble, actor addresses or a rollback image. Field names are durable IDs.
struct campaign {
    unsigned world{}, stage{}, mode{}, players{1};
    float energy{}, turbo{};
    unsigned bonus{}, best_ms{}, unlocked{1};
    unsigned balls{}, selected{}, total_ms{}, world_ms{};
    bool valid() const noexcept {
        return mojo::campaign::valid(world, stage) && !mode && players == 1 && hoshino::reflection::all_finite(*this) &&
               energy >= 0 && turbo >= 0 && turbo <= 12 && unlocked >= stage &&
               unlocked <= mojo::campaign::regular && bonus <= 15 && !(balls & ~0x1ff0u) && selected<=3 &&
               (!selected || (balls & (16u << (3*(selected-1))))) && world_ms<=total_ms && energy<=3600000.f;
    }
    bool operator==(const campaign &) const = default;
};
// SaveBestTimes is independent of campaign slots. Zero denotes an empty rank.
struct best_times {
    std::array<std::array<unsigned, 3>, mojo::campaign::count> stages{};
    unsigned cleared{}, golf_award{};
    constexpr auto &stage(this auto &self, unsigned index) noexcept pre(index < mojo::campaign::count) {
        return self.stages[index];
    }
    bool valid() const noexcept {
        if (cleared > 1 || (golf_award != 0 && golf_award != 2 && golf_award != 3)) return false;
        for (const auto &row : stages) {
            unsigned prev = 0;
            for (auto ms : row) {
                if (ms && (ms < prev || ms >= 147483647)) return false;
                prev = ms ? ms : 147483647;
            }
        }
        return true;
    }
    bool operator==(const best_times &) const = default;
};
enum class category { display, graphics, audio, gameplay };
enum class widget { toggle, slider, mode, resolution, aspect, rate, endpoint, antialiasing };
enum class window_mode : unsigned { borderless, windowed };
enum class ratio : unsigned { automatic, classic, wide, desktop, ultra };
enum class limit : unsigned { unlimited, refresh };
// Preserve the original On value in existing settings.bin files.
enum class antialias : unsigned { off, edge, ssaa, hybrid };
inline constexpr std::string_view aa_names[]{"Off","Edge AA","4x SSAA","Hybrid 4x MSAA"};
inline constexpr unsigned rates[]{0,1,30,60,75,90,100,120,144,165,180,200,240,300,360};
struct setting {
    category tab;
    unsigned row;
    widget kind;
    std::string_view label;
    unsigned low{},high{1};
    bool owner{};
    constexpr setting() = default;
    consteval setting(category t,unsigned r,widget k,std::string_view text,unsigned lo=0,unsigned hi=1,bool own=false)
        : tab(t),row(r),kind(k),label(std::define_static_string(text)),low(lo),high(hi),owner(own) {}
};
struct display_options {
    window_mode mode{};
    unsigned width{},height{};
    ratio aspect{};
    bool operator==(const display_options &) const = default;
};
struct [[=hoshino::options_catalog<setting>{}]] preferences {
    [[=setting(category::audio,2,widget::slider,"Music Volume",.hi=10)]] unsigned music{5};
    [[=setting(category::audio,1,widget::slider,"SFX Volume",.hi=10)]] unsigned effects{10};
    [[=setting{category::gameplay,4,widget::toggle,"Gamepad Y"}]] unsigned invert_y{};
    [[=setting(category::gameplay,0,widget::toggle,"Stage Help",.own=true)]] unsigned stage_help{1};
    [[=setting{category::audio,4,widget::toggle,"Vibration"}]] unsigned vibration{1};
    [[=setting(category::gameplay,1,widget::toggle,"Auto Save",.own=true)]] unsigned autosave{};
    [[=setting{category::audio,3,widget::toggle,"3D Audio"}]] unsigned spatial_audio{1};
    [[=setting(category::gameplay,2,widget::slider,"Mouse Sensitivity",.lo=1,.hi=20)]] unsigned sensitivity{10};
    [[=setting{category::gameplay,3,widget::toggle,"Mouse Y"}]] unsigned mouse_y{};
    [[=setting{category::display,0,widget::mode,"Mode"}]] window_mode mode{};
    [[=setting(category::display,1,widget::resolution,"Resolution",.hi=65535)]] unsigned width{};
    unsigned height{};
    [[=setting(category::display,2,widget::aspect,"Aspect Ratio",.hi=4)]] ratio aspect{};
    [[=setting(category::display,3,widget::rate,"Framerate",.hi=360)]] limit framerate{};
    [[=setting{category::display,4,widget::toggle,"VSync"}]] unsigned vsync{1};
    [[=setting{category::display,5,widget::toggle,"FPS Counter"}]] unsigned fps{};
    [[=setting(category::graphics,0,widget::antialiasing,"Anti-Aliasing",.hi=std::size(aa_names)-1)]] antialias aa{};
    [[=setting{category::audio,0,widget::endpoint,"Audio Output"}]] hoshino::hash128 endpoint{};
    display_options display() const noexcept {return {mode,width,height,aspect};}
    void apply(display_options d) noexcept {mode=d.mode;width=d.width;height=d.height;aspect=d.aspect;}
    bool valid() const noexcept;
    bool operator==(const preferences &) const = default;
};
// The Options menu: hoshino::options generates the per-page row order for owners and guests,
// index dispatch and the range check from the [[=setting]] annotations.
namespace controls {
using catalog = hoshino::options<preferences>;
using page = catalog::page;
inline constexpr const auto &table = catalog::table;
inline void dispatch(preferences &values, unsigned index, auto visit) noexcept { catalog::dispatch(values, index, visit); }
}
inline bool preferences::valid() const noexcept {
    return (!width==!height) && height<=65535 && std::ranges::contains(rates,unsigned(framerate)) &&
           controls::catalog::in_range(*this);
}
inline auto invalid(std::errc e = std::errc::invalid_argument) { return std::unexpected(std::make_error_code(e)); }
template <class T>
using codec = hoshino::signed_settings<T,1,
    std::same_as<T,campaign> ? 0x31474a4du : std::same_as<T,best_times> ? 0x32544a4du : 0x31534a4du>;
// Six visible entries in UpdateSaveGameOverlay. Native slice uses one page.
inline constexpr unsigned slots = 6;
enum class action { scan, autosave, write, load, erase, settings, read_settings, read_times, write_times };
struct request {
    action op{};
    unsigned slot{};
    campaign progress{};
    preferences options{};
    bool overwrite{};
    best_times times{};
};
// File metadata stays out of the durable campaign schema. Read on the
// storage worker so the file browser never queries the filesystem.
using file_dates = std::array<std::array<char,21>,slots+1>;
struct reply {

    std::error_code error{};
    unsigned occupied{};
    file_dates dates{};
    // Zero means unreadable or absent. Occupancy keeps unreadable slots deletable.
    std::array<unsigned, slots + 1> stages{};
    campaign progress{};
    preferences options{};
    best_times times{};
};
struct store {
    using request = save::request;
    using reply = save::reply;
    fs::path root;
    static result<bool> exists(const fs::path &p) { return hoshino::save::exists(p); }
    fs::path path(unsigned i) const {
        if (i == slots)
            return root / "autosave.bin";
        return root / std::format("slot-{:02}.bin", i + 1);
    }
    template <class T> result<T> read(const fs::path &p) const {
        return hoshino::save::read<codec<T>>(p);
    }
    template<class T> result<void> publish_record(const fs::path &p,const T &value) const {
        return hoshino::save::publish<codec<T>>(p,value);
    }
    result<reply> execute(request q) const {
        if (q.op == action::autosave) {
            q.slot = slots;
            q.overwrite = true;
        } else if (q.slot >= slots && !(q.slot == slots && q.op == action::load))
            return invalid();
        reply r{};
        std::error_code ec;
        match(q.op) {
        case action::scan => {
            for (unsigned i = 0; i <= slots; ++i)
                if (exists(path(i))??) {
                    r.occupied |= 1u << i;
                    auto modified = fs::last_write_time(path(i),ec);
                    if (!ec) {
                        using namespace std::chrono;
                        auto when = fs::file_time_type::clock::to_sys(modified);
                        auto day = floor<days>(when);
                        auto date = year_month_day(day);
                        auto time = hh_mm_ss(floor<minutes>(when-day));
                        std::format_to_n(r.dates[i].data(),20,"{:02}/{:02}/{:04} {:02}:{:02}",
                            unsigned(date.month()),unsigned(date.day()),int(date.year()),
                            time.hours().count(),time.minutes().count());
                    }
                    if (auto c = read<campaign>(path(i)))
                        r.stages[i] = 1 + mojo::campaign::index(c->world, c->stage);
                }
            return r;
        }
        case action::read_times or action::write_times => {
            auto p = root / "best-times.bin";
            if (exists(p)??)
                r.times = read<best_times>(p)??;
            if (q.op == action::write_times) {
                publish_record(p,q.times)??;
                r.times = q.times;
            }
            return r;
        }
        case action::read_settings => {
            auto p=root / "settings.bin";
            if (exists(p)??)
                r.options = read<preferences>(p)??;
        }
        case action::load => {
            auto p=path(q.slot);
            if (!(exists(p)??))
                return invalid(std::errc::no_such_file_or_directory);
            r.progress = read<campaign>(p)??;
        }
        case action::erase => {
            auto p=path(q.slot);
            if (!q.overwrite || !(exists(p)??))
                return invalid();
            if (!fs::remove(p, ec))
                return ec ? std::unexpected(ec) : invalid(std::errc::no_such_file_or_directory);
        }
        case action::autosave or action::write or action::settings => {
            bool settings=q.op==action::settings;
            auto p=settings?root / "settings.bin":path(q.slot);
            if (!settings && !q.overwrite && (exists(p)??))
                return invalid(std::errc::file_exists);
            if(settings) publish_record(p,q.options)??;
            else publish_record(p,q.progress)??;
        }
        }
        return r;
    }
};
// Consume the previous completion before issuing another request. Join only at shutdown.
using service = hoshino::save::service<store>;
}
