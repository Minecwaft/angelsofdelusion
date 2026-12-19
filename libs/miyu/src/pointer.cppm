export module miyu:pointer;
import std;
import hoshino;

export namespace miyu {
template <class Command> struct target {
    Command op{};
    int row{-1};
    bool repeat{};
    bool operator==(const target &) const = default;
};
template <class Command, unsigned Width, unsigned Height, std::size_t Capacity = 48>
struct pointer_map {
    using command_type = Command;
    using target = miyu::target<Command>;
    static constexpr float width = Width, height = Height;
    struct rect {
        float x, y, width, height;
        target item;
        float thumb_offset{}, thumb_size{}; // fractions of the vertical track
    };
    std::inplace_vector<rect, Capacity> items;
    unsigned page{};
    float sx{}, sy{}, ox{}, oy{};
    std::optional<target> hover, armed, click, focused;
    std::uint64_t deadline{};
    bool repeated{};
    float fraction{};
    std::optional<rect> drag;
    std::optional<target> changed;
    void cancel_press() noexcept { drag.reset(); changed.reset(); armed.reset(); click.reset(); hover.reset(); focused.reset(); }
    void begin(unsigned screen, float window_width, float window_height, float horizontal, float vertical) noexcept {
        const float w = window_width * horizontal, h = window_height * vertical;
        const float x = (window_width - w) * .5f, y = (window_height - h) * .5f;
        if (page != screen || sx != w || sy != h || ox != x || oy != y) cancel_press();
        page = screen; items.clear(); sx = w; sy = h; ox = x; oy = y;
    }
    // Regions past Capacity are dropped: the page keeps working with what fits.
    void add(float x, float y, float w, float h, Command op = {}, int row = -1, bool repeat = false,
             float thumb_offset = 0, float thumb_size = 0) noexcept {
        if (items.size() < items.capacity()) items.unchecked_push_back({x, y, w, h, {op, row, repeat}, thumb_offset, thumb_size});
    }
    std::optional<target> hit(float x, float y) const noexcept {
        for (auto &r : items)
            if (x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height) return r.item;
        return {};
    }
    // code: 0 move, 1 press, 2 release. time and frequency are QPC ticks.
    [[=hoshino::hot]] void pointer(int x, int y, unsigned code, std::uint64_t time, std::uint64_t frequency) noexcept {
        if (!sx || !sy) return;
        float px = (x - ox) * width / sx, py = (y - oy) * height / sy;
        auto item = hit(px, py);
        if (code == 1 && item && (item->op == Command::slider || item->op == Command::scrollbar)) {
            for (auto &r : items)
                if (r.item == *item) {
                    drag = r;
                    if (item->op == Command::scrollbar) {
                        // Keep the point grabbed on the thumb under the pointer.
                        // Clicking the rest of the track grabs the thumb at its center.
                        float size = r.height * r.thumb_size;
                        float grab = py - r.y - r.height * r.thumb_offset;
                        drag->y += grab >= 0 && grab <= size ? grab : size * .5f;
                        drag->height -= size;
                    }
                    break;
                }
        }
        if (drag) {
            hover.reset(); armed.reset(); click.reset();
            const bool vertical = drag->item.op == Command::scrollbar;
            const float span = vertical ? drag->height : drag->width;
            const float delta = vertical ? py - drag->y : px - drag->x;
            fraction = span > 1e-4f ? std::clamp(delta / span, 0.f, 1.f) : 0.f;
            changed = focused = drag->item;
            if (code == 2) drag.reset();
            return;
        }
        if (armed != item) armed.reset();
        if (focused != item || code == 1) hover = item;
        focused = item;
        if (code == 1) { armed = item; deadline = time + frequency * 350 / 1000; repeated = false; }
        if (code == 2) {
            if (armed && !repeated) click = item;
            armed.reset();
        }
    }
    bool points_to(Command op, int row = -1) const noexcept { return focused && focused->op == op && focused->row == row; }
    // The next click, or an auto-repeat of a held repeat region (350 ms delay, then every 80 ms).
    std::optional<target> take(std::uint64_t time, std::uint64_t frequency) noexcept {
        if (armed && armed->repeat && time >= deadline) {
            repeated = true; deadline += frequency * 80 / 1000; return armed;
        }
        return std::exchange(click, {});
    }
};
}

export namespace miyu {
// A popup list with its own cursor and a window of `capacity` visible rows.
template <class Kind, unsigned Capacity = 5> struct dropdown {
    static constexpr unsigned capacity = Capacity;
    Kind kind{};
    unsigned count{}, selected{}, cursor{}, first{};
    explicit operator bool() const noexcept { return count != 0; }
    unsigned visible() const noexcept { return std::min(capacity, count); }
    void center(unsigned index) noexcept {
        cursor = index;
        first = std::min(index - std::min(index, capacity / 2), count - visible());
    }
    void scroll(float fraction) noexcept {
        if (!count) return;
        first = unsigned(std::round(fraction * (count - visible())));
        cursor = std::clamp(cursor, first, first + visible() - 1);
    }
    bool move(bool backward) noexcept {
        if (backward ? cursor == 0 : cursor + 1 >= count) return false;
        focus(backward ? cursor - 1 : cursor + 1);
        return true;
    }
    void focus(unsigned index) noexcept {
        cursor = index;
        if (index < first) first = index;
        if (index >= first + capacity) first = index + 1 - capacity;
    }
};
}
