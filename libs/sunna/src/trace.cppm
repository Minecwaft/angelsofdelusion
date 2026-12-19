export module sunna:trace;
import std;
import hoshino;
import :api;

export namespace sunna {
using hoshino::level_of;
using hoshino::trace_info;
using hoshino::trace_level;
// message() also names sunna::error's texts (:api); the trace_kind overload is hoshino's.
using hoshino::message;

// `value` in trace_event, by kind, is noted after each description.
enum class trace_kind : std::uint8_t {
    connected [[=trace_info{trace_level::info, "connection established"}]],               // 1: incoming
    disconnected [[=trace_info{trace_level::info, "connection closed"}]],                 // reason code
    timed_out [[=trace_info{trace_level::warning, "the peer stopped answering"}]],        // 0
    connect_failed [[=trace_info{trace_level::warning, "a connection attempt failed"}]],  // sunna::error
    refused [[=trace_info{trace_level::info, "a connection request was refused"}]],       // refuse reason
    cookie_rejected [[=trace_info{trace_level::warning, "an accept carried a wrong, altered or expired cookie"}]],
    spoofed [[=trace_info{trace_level::warning, "a datagram's source does not match its connection"}]],
    key_failure [[=trace_info{trace_level::error, "key agreement failed"}]],
    retransmit [[=trace_info{trace_level::trace, "a frame was sent again"}]],             // frames resent
    rto [[=trace_info{trace_level::debug, "a retransmission timeout fired"}]],            // rto in µs
    loss [[=trace_info{trace_level::debug, "a datagram was declared lost"}]],             // datagram sequence
    backpressure [[=trace_info{trace_level::debug, "a frame could not be stored; its datagram was not acknowledged"}]],
    malformed [[=trace_info{trace_level::warning, "received bytes violate the protocol"}]],
    rejected [[=trace_info{trace_level::warning, "a sealed datagram failed authentication or replay checks"}]],
    io_error [[=trace_info{trace_level::error, "the endpoint rejected a datagram"}]],
    player_joined [[=trace_info{trace_level::info, "a player took a slot"}]],             // slot
    player_left [[=trace_info{trace_level::info, "a player left its slot"}]],             // slot
    player_refused [[=trace_info{trace_level::warning, "a connection was refused: every player slot is taken"}]],
    misprediction [[=trace_info{trace_level::debug, "a prediction differed from the snapshot"}]], // tick
    desync [[=trace_info{trace_level::error, "a decoded snapshot's hash differed from the server's"}]], // tick
    missing_baseline [[=trace_info{trace_level::warning, "a snapshot's baseline is no longer held"}]], // tick
};

struct trace_event {
    trace_kind kind;
    peer_id peer; // peer_id{} when no connection is involved
    std::uint64_t value;
};

template <class Stats, class F> constexpr void for_each_stat(const Stats &stats, F &&f) {
    template for (constexpr auto m : std::meta::nonstatic_data_members_of(^^Stats, std::meta::access_context::current())) {
        f(std::meta::identifier_of(m), stats.[:m:]);
    }
}

using trace_ref = hoshino::trace_ref<trace_event>;
}
