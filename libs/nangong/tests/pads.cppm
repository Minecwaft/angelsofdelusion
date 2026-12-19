export module nangong_tests.pads;
import std;
import madi;
import madi.bench;
import nangong;
import nangong.gameinput;
import hoshino;

export namespace nangong_tests {
[[=madi::Suite{"input","provisional GameInput links and maps synthetic controller lifecycle"}]]
void controllers() {
    using namespace nangong;
    using enum nangong::pads::event;
    // Keep the full registration path in the link without invoking it.
    auto volatile link=&gamepads<32,2>::start;
    madi::EXPECT!(link!=nullptr && nangong::pads::timestamp(50,60,1000,10000000)==900);
    gamepads<32,2> pad(0);
    nangong::pads::rumble bad{1.1f};
    madi::EXPECT!(!bad.valid() && !pad.play({},bad));
    gamepads<32,2> arcade(0);
    nangong::pads::sample stick{7,10,12,{},0x102,nangong::pads::arcade_layout,1,1,connected};
    arcade.ingest(stick);
    stick.type=reading;
    arcade.ingest(stick);
    auto events=arcade.stream.gameplay.through(12,[](observation) noexcept -> result<void> {return {};});
    madi::EXPECT!(events==3);
    provider_route route{provider_choice::gameinput,{1,1},{0,1}};
    madi::EXPECT!(route.accepts(provider_choice::gameinput,{0,1}) && !route.accepts(provider_choice::hid,{1,1}));
    nangong::pads::sample s{12,30,40,{1,-1,0,0,0.5f,1},3,7,2,3,connected};
    state controls;
    bool ok=true;
    auto audit=madi::bench::count([&] {
        pad.ingest(s);s.type=reading;pad.ingest(s);
        auto n=pad.stream.gameplay.through(40,[&](observation e) noexcept -> result<void>{
            ok &= controls.apply(e);return {};
        });
        ok &= n==9 && controls.axes[4]==16383 && controls.axes[5]==32767 && controls.buttons[1];
        s.type=removed;pad.ingest(s);
        s.type=reading;pad.ingest(s);
        ok &= !pad.stream.latest({0,1}) && pad.rejected()==1;
    });
    madi::EXPECT!(audit && audit->allocations_tracked && !audit->allocations && ok);
}

[[=madi::Suite{"input","gamepads::release_held releases held buttons and the next reading presses again"}]]
void pad_focus_release() {
    using namespace nangong;
    using enum nangong::pads::event;
    gamepads<64,2> pad(0);
    nangong::pads::sample s{12,30,40,{},0b101,7,2,3,connected};
    pad.ingest(s);
    s.type=reading;
    pad.ingest(s); // buttons 0 and 2 down
    state controls;
    bool ok=true;
    auto drain=[&] {
        return pad.stream.gameplay.through(~0ull,[&](observation e) noexcept -> result<void> {
            ok &= controls.apply(e);return {};
        });
    };
    (void)drain();
    madi::EXPECT!(controls.buttons[0] && controls.buttons[2] && !controls.buttons[1]);
    pad.release_held();
    madi::EXPECT!(drain()==2 && ok && !controls.buttons[0] && !controls.buttons[2]);
    pad.release_held(); // nothing held: no reports
    madi::EXPECT!(drain()==0);
    // The pad's next reading comes after the release (which is stamped with the current time).
    s.capture=s.source=std::uint64_t(hoshino::clock::qpc());
    pad.ingest(s); // still down on return: reported as fresh presses, not swallowed
    madi::EXPECT!(drain().value_or(0)>=2 && ok && controls.buttons[0] && controls.buttons[2]);
}
}
