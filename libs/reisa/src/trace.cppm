export module reisa:trace;
import std;
import hoshino;
import :core;

export namespace reisa {
using hoshino::level_of;
using hoshino::message;
using hoshino::trace_info;
using hoshino::trace_level;

// The meaning of trace_event's fields, by kind, follows each description.
enum class trace_kind : std::uint8_t {
    entity_limit [[=trace_info{trace_level::warning, "the entity pool is full"}]],                   // value: capacity
    table_limit [[=trace_info{trace_level::warning, "the archetype table limit was reached"}]],       // value: max_tables
    commit_failed [[=trace_info{trace_level::error, "the operating system refused to commit memory"}]], // component
    query_cache_full [[=trace_info{trace_level::warning,
                                   "the query cache is full; the query scans every table"}]],       // value: max_queries
    command_failed [[=trace_info{trace_level::warning, "a recorded command could not be applied"}]], // entity, component, value: op
    restore_failed [[=trace_info{trace_level::error, "a snapshot could not be restored"}]],           // value: reisa::error
    dynamic_rejected [[=trace_info{trace_level::info, "a runtime component definition was refused"}]], // value: reisa::error
    desync [[=trace_info{trace_level::error, "two world hashes of one tick differ"}]],                // value: tick (emitted by callers)
    large_pages_unavailable [[=trace_info{trace_level::info,
                                          "large pages were requested but SeLockMemoryPrivilege is not held; 4 KiB pages"}]],
    replica_load_failed [[=trace_info{trace_level::error,
                                      "a replicated image could not be loaded into the world"}]], // value: reisa::error (reisa.sunna)
};

struct trace_event {
    trace_kind kind;
    std::uint32_t component = ~0u; // a component id, when one is involved
    entity target = entity::null();
    std::uint64_t value = 0;
};

using trace_ref = hoshino::trace_ref<trace_event>;
}
