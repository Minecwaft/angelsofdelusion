export module norma_tests.cue;
import std;
import norma;
import madi;
export namespace norma_tests::test_cue {
using namespace norma;
[[=madi::Suite{"cue", "relative filenames and gaps"}]] void valid() {
    auto r = cue::parse(
        "\xef\xbb\xbf"
        "file \"disc a.bin\" binary\r\nTRACK 01 mode2/2352\nPREGAP 00:02:00\nINDEX 00 00:00:01\nINDEX 01 00:00:03");
    madi::EXPECT!(r && r->index==3 && r->stored_gap==2 && r->pregap==150);
}
[[=madi::Suite{"cue", "a sibling track cannot be in a subdirectory"}]] void sibling() {
    constexpr limits local{.sibling_track = true};
    madi::EXPECT!(cue::parse("FILE \"disc a.bin\" BINARY\nTRACK 01 MODE2/2352\nINDEX 01 00:00:00", local));
    for (auto s : {"FILE sub/a.bin BINARY\nTRACK 01 MODE2/2352\nINDEX 01 00:00:00",
                   "FILE .\\sub\\a.bin BINARY\nTRACK 01 MODE2/2352\nINDEX 01 00:00:00"}) {
        madi::EXPECT!(cue::parse(s));
        auto r = cue::parse(s, local);
        madi::EXPECT!(!r && r.error().code == error_code::invalid_path);
    }
}
[[=madi::Suite{"cue", "invalid tracks paths and times"}]] void invalid() {
    for (auto s : {"FILE NUL.bin BINARY", "FILE ../a BINARY", "FILE C:\\a BINARY",
                   "FILE a BINARY\nTRACK 01 AUDIO\nINDEX 01 00:00:00",
                   "FILE a BINARY\nTRACK 01 MODE1/2048\nINDEX 01 00:00:75",
                   "FILE a BINARY\nTRACK 01 MODE1/2048\nINDEX 01 00:60:00"})
        madi::EXPECT!(!cue::parse(s));
}
}
