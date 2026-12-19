export module sunna_tests.doro;
import std;
import madi;
import sunna;
import doro;

export namespace sunna_tests::doro_trace {
// The sink passes bind()'s proof (compile time) and runs before doro is started.
[[=madi::Suite{"trace", "doro::trace binds sunna events"}]] void doro_binding() {
    const auto ref = doro::trace<sunna::trace_event>();
    madi::EXPECT!(static_cast<bool>(ref));
    ref.on_trace(sunna::trace_event{sunna::trace_kind::connected, sunna::peer_id{1, 1}, 1});
    doro::log_stats("peer", sunna::peer_stats{});
}
}
