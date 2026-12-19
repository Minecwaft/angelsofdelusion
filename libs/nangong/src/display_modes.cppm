export module nangong:display_modes;
import std;
import hoshino;
import :display;
import :window;

export namespace nangong {
struct screen_size {
    unsigned w{}, h{};
    bool operator==(const screen_size &) const = default;
};
template <class Options> struct display_catalog {
    nangong::window::monitor_info monitor{};
    unsigned hz{60};
    std::inplace_vector<screen_size, 32> sizes[2];
    void refresh(nangong::window::monitor_info m) noexcept {
        auto &d = m.desktop;
        if (!sizes[0].empty() && monitor == m) return;
        monitor = m;
        hz = d.hz > 1 ? d.hz : 60;
        for (unsigned i = 0; i < 2; ++i) {
            auto &list = sizes[i];
            list.clear();
            int w = i ? m.work_width - m.frame.width : d.width, h = i ? m.work_height - m.frame.height : d.height;
            auto add = [&](screen_size s) {
                if (s.w >= 640 && s.h >= 448 && int(s.w) <= w && int(s.h) <= h && !std::ranges::contains(list, s))
                    list.push_back(s);
            };
            constexpr screen_size common[]{{640, 480}, {800, 600}, {960, 540}, {1024, 768}, {1152, 648}, {1280, 720},
                {1280, 800}, {1280, 960}, {1280, 1024}, {1366, 768}, {1440, 900}, {1600, 900}, {1680, 1050},
                {1920, 1080}, {1920, 1200}, {2560, 1080}, {2560, 1440}, {2560, 1600}, {3200, 1800}, {3440, 1440},
                {3840, 1600}, {3840, 2160}, {5120, 1440}, {5120, 2880}, {7680, 4320}};
            for (auto s : common) add(s);
            for (unsigned p : {50, 67, 75, 85, 100}) add({unsigned(d.width) * p / 100, unsigned(d.height) * p / 100});
            std::ranges::sort(list, {}, [](screen_size s) { return s.w * 65536u + s.h; });
            if (!i && !list.empty()) list.back() = {}; // Native follows the active monitor.
        }
    }
    bool supports(const Options &d) const noexcept {
        return std::ranges::contains(sizes[unsigned(d.mode)], screen_size{d.width, d.height});
    }
    bool place(nangong::window &window, const Options &settings) const noexcept {
        using namespace nangong;
        if (!supports(settings)) return false;
        auto d = monitor.desktop;
        if (!unsigned(settings.mode)) return bool(window.configure(mode::borderless, d, true));
        d.width = int(settings.width);
        d.height = int(settings.height);
        d.x = monitor.left + (monitor.work_width - monitor.frame.width - d.width) / 2;
        d.y = monitor.top + (monitor.work_height - monitor.frame.height - d.height) / 2;
        return bool(window.configure(mode::windowed, d, true));
    }
};

// apply: the caller is switching modes; presenting: waiting for the first frame in the new mode;
// confirm: counting down for Keep; revert: the caller restores the confirmed options.
enum class display_change { none, apply, presenting, confirm, revert };
template <class Options> struct display_confirm {
    static constexpr float keep_seconds = 15;
    Options pending{};
    display_change transition{};
    float seconds{};
    unsigned revision{}; // bumps whenever visible state changes
    // The first frame in the new mode was presented: start the Keep countdown.
    bool presented(bool accepted) noexcept {
        if (!accepted || transition != display_change::presenting) return false;
        transition = display_change::confirm; seconds = keep_seconds; ++revision;
        return true;
    }
    // True once the countdown expired or the window lost focus: the caller reverts.
    bool expired(float dt, bool active) noexcept {
        if (transition != display_change::confirm && transition != display_change::presenting) return false;
        seconds -= dt;
        return !active || seconds <= 0;
    }
    void revert(const Options &confirmed) noexcept {
        if (transition == display_change::presenting || transition == display_change::confirm) transition = display_change::revert;
        else if (transition != display_change::revert) transition = display_change::none;
        pending = confirmed;
        ++revision;
    }
};
}
