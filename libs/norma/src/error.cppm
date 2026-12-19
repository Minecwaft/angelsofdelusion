export module norma:error;
import std;
import hoshino;
import :limits;

export namespace norma {
enum class error_code : std::uint16_t {
    invalid_argument,
    invalid_path,
    not_found,
    ambiguous_name,
    stale_handle,
    io_failure,
    unexpected_eof,
    integer_overflow,
    out_of_bounds,
    capacity_exceeded,
    invalid_signature,
    invalid_header,
    invalid_record,
    invalid_extent,
    invalid_sector,
    invalid_encoding,
    inconsistent_metadata,
    unsupported_format,
    unsupported_feature,
    checksum_mismatch,
    insufficient_buffer,
    output_exists
};
enum class operation : std::uint16_t {
    binary,
    open,
    read,
    write,
    cue,
    sector,
    volume,
    directory,
    lookup,
    archive,
    decode,
    config,
    elf,
    tim2,
    vag,
    hash,
    mpeg2
};
struct failure {
    error_code code;
    operation where;
    offset at{}, expected{}, observed{};
    unsigned record{};
    std::error_code platform{};
    size completed{};
};
static_assert(sizeof(failure) <= 64 && alignof(failure) <= 64);
template <class T> using result = hoshino::result<T, failure>;
inline auto fail(error_code c, operation op, offset at = 0, size expected = 0, size observed = 0,
                 unsigned record = 0) noexcept {
    return std::unexpected(failure{c, op, at, expected, observed, record});
}
enum class event_kind {
    opened [[=hoshino::trace_info{hoshino::trace_level::debug, "norma opened"}]],
    closed [[=hoshino::trace_info{hoshino::trace_level::debug, "norma closed"}]],
    selected [[=hoshino::trace_info{hoshino::trace_level::debug, "norma selected"}]],
    mounted [[=hoshino::trace_info{hoshino::trace_level::debug, "norma mounted"}]],
    invalid [[=hoshino::trace_info{hoshino::trace_level::warning, "norma invalid"}]],
    unsupported [[=hoshino::trace_info{hoshino::trace_level::warning, "norma unsupported"}]],
    capacity [[=hoshino::trace_info{hoshino::trace_level::warning, "norma capacity"}]],
    hashed [[=hoshino::trace_info{hoshino::trace_level::debug, "norma hashed"}]],
    parsed [[=hoshino::trace_info{hoshino::trace_level::debug, "norma parsed"}]],
    extracted [[=hoshino::trace_info{hoshino::trace_level::debug, "norma extracted"}]]
};
struct event {
    event_kind kind;
    size value;
};
using trace = hoshino::trace_ref<event>;
struct reader_stats {
    size physical_bytes{}, logical_bytes{}, read_calls{}, sectors_visited{}, indexed_records{}, metadata_bytes{},
        scratch_peak{}, validation_failures{};
};
}
