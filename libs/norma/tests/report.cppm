export module norma_tests.report;
import std;
import norma.report;
import norma_fixtures;
import madi;
export namespace norma_tests::reports {
using namespace norma;
[[=madi::Suite{"report", "coverage counts aliases gaps and boundaries above four GiB"}]] void ranges() {
    constexpr size base = 1ull << 32;
    coverage map(base + 20);
    madi::REQUIRE!(map.claim({base,10},1) && map.claim({base+4,10},2));
    madi::REQUIRE!(map.claim({base+14,6},3) && !map.claim({base+19,2},4));
    size next = 0;
    bool contiguous = true;
    auto counts = map.visit([&](byte_range b, const auto &) {
        contiguous &= next == b.begin;
        next += b.length;
    });
    madi::EXPECT!(contiguous && next==base+20 && counts.unknown==base && counts.owned==14 && counts.shared==6);
}
[[=madi::Suite{"report", "escaped text fixed columns and failed output"}]] void text() {
    std::string out;
    auto w_sink = [&](bytes b) -> result<void> {
        out += text_view(b);
        return {};
    };
    report_text w(w_sink);
    w.line(escaped("x\n\\y\t"));
    w.line(std::string(133, 'a'));
    madi::REQUIRE!(w.finish());
    madi::EXPECT!(out=="x\\x0A\\\\y\\x09\n"+std::string(132,'a')+"\n        a\n");
    auto bad_sink = [](bytes) -> result<void> { return fail(error_code::io_failure, operation::write); };
    report_text bad(bad_sink);
    bad.line("fail");
    madi::EXPECT!(!bad.finish());
}
[[=madi::Suite{"report", "multi extent and versioned ISO inventory across three sector layouts"}]] void media() {
    auto cooked = fixtures::iso();
    for (unsigned mode = 0; mode <= 2; ++mode) {
        auto b = mode ? fixtures::raw(cooked, mode) : cooked;
        auto d = disc::from(source(b), mode == 1 ? layout::mode1 : mode == 2 ? layout::mode2 : layout::cooked);
        madi::REQUIRE!(d);
        auto fs = iso9660::mount(*d);
        madi::REQUIRE!(fs);
        std::string prior;
        for (bool quick : {false, false, true}) {
            std::string text;
            auto w_sink = [&](bytes chunk) -> result<void> {
                text += text_view(chunk);
                return {};
            };
            report_text w(w_sink, {quick});
            madi::REQUIRE!(atlas::generate(w,"test.iso",source(b),*fs,{}) && w.finish() && !w.issues);
            madi::EXPECT!(text.contains("/SUB/A.BIN;1") && text.contains("/B.;1") && text.contains("/B.;2"));
            madi::EXPECT!(text.contains("#2   LBA 23..23") && text.contains("Unreferenced 2,048"));
            madi::
                EXPECT!(text.contains("Exact duplicate of ID")==!quick && text.contains("metadata sample")==!quick);
            if (!quick && !prior.empty())
                madi::EXPECT!(prior==text);
            prior = std::move(text);
        }
    }
}
}
