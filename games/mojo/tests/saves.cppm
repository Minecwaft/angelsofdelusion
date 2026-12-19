export module mojo_tests.saves;
import std;
import hoshino;
import mojo.save;
#ifdef MOJO_RENDER
import mojo.live;
#endif
import madi;

export namespace mojo_tests::saves {
[[=madi::Suite{"saves", "slots, autosave, preferences, records and asynchronous deletion"}]]
void persistence() {
    using namespace mojo::save;
    std::error_code ec;
    auto parent = fs::temp_directory_path(ec);
    madi::REQUIRE!(!ec);
    auto path = parent / std::format("mojo-save-{}", hoshino::clock::qpc());
    madi::REQUIRE!(fs::create_directory(path, ec));
    defer { fs::remove_all(path, ec); };
    store test{path};
    campaign c{1, 1};
    preferences p{4, 5, 1};
    p.fps = 1;
    p.vsync = 0;
    madi::REQUIRE!(test.execute({action::write, 2, c}));
    madi::EXPECT!(!test.execute({action::write, 2, c}));
    madi::EXPECT!(!test.execute({action::erase, 2}));
    madi::EXPECT!(!test.execute({action::load, slots}));
    auto scan = test.execute({action::scan});
    madi::REQUIRE!(scan && scan->occupied == 4);
    c.best_ms = 8432;
    madi::REQUIRE!(test.execute({action::write, 2, c, {}, true}));
    madi::REQUIRE!(test.execute({action::settings, 0, {}, p}));
    auto load = test.execute({action::load, 2}), prefs = test.execute({action::read_settings});
    madi::EXPECT!(load && load->progress == c);
    madi::EXPECT!(prefs && prefs->options == p);
    c.world = 9;
    c.stage = c.unlocked = 11;
    c.energy = 2375;
    c.turbo = 3;
    c.bonus = 9;
    c.selected = 2;
    c.balls = 0x1ff0;
    c.world_ms = 15000;
    c.total_ms = 111000;
    madi::REQUIRE!(test.execute({action::autosave, 0, c}));
    madi::EXPECT!(!test.execute({action::write, slots, c, {}, true}));
    madi::EXPECT!(!test.execute({action::erase, slots, {}, {}, true}));
    auto automatic = test.execute({action::load, slots});
    scan = test.execute({action::scan});
    madi::REQUIRE!(automatic && automatic->progress == c);
    madi::REQUIRE!(scan && scan->dates[2][0] && scan->dates[slots][0]);
    madi::EXPECT!(scan->stages[2] == 1 && scan->stages[slots] == 99 && scan->occupied == (4 | (1u << slots)));
    service worker(store{path});
    madi::REQUIRE!(worker.submit({action::erase, 2, {}, {}, true}));
    madi::EXPECT!(!worker.submit({action::scan}));
    reply done{};
    while (!worker.poll(done))
        std::this_thread::yield();
    madi::EXPECT!(!done.error && !test.execute({action::load, 2}));
    request records{action::write_times};
    records.times.stage(99) = {65000, 0, 0};
    records.times.cleared = 1;
    records.times.stage(0) = {7837, 8432, 9435};
    madi::REQUIRE!(worker.submit(records));
    while (!worker.poll(done))
        std::this_thread::yield();
    auto times = test.execute({action::read_times});
    madi::EXPECT!(!done.error && times && times->times == records.times);
#ifdef MOJO_RENDER
    mojo::live::menu menu;
    auto finish = [&] {
        while (menu.visible == mojo::live::page::busy) {
            menu.poll(worker);
            std::this_thread::yield();
        }
        return menu.visible == mojo::live::page::closed;
    };
    menu.slot = slots;
    menu.op = action::load;
    menu.request(worker, menu.op);
    madi::REQUIRE!(finish() && menu.load_stage && menu.progress == c);
    menu.prefs.autosave = 1;
    menu.op = action::settings;
    menu.request(worker, menu.op);
    madi::REQUIRE!(finish());
    prefs = test.execute({action::read_settings});
    madi::EXPECT!(prefs && prefs->options == menu.prefs);
#endif
}
}
