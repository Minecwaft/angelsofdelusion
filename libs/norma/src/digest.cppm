export module norma:digest;
import std;
import hoshino;
import :source;
import :binary;
import :limits;
import :error;

export namespace norma {
using digest = hoshino::hash128;
inline result<digest> xxh128(const source &src, buffer scratch, trace log = {}) {
    hoshino::lane_hasher stream(0, src.length());
    auto update = [&](bytes chunk) -> result<void> {
        stream.feed(chunk.data(), chunk.size());
        return {};
    };
    src.stream(scratch, update)??;
    log.on_trace({event_kind::hashed, src.length()});
    return stream.finish();
}
inline result<void> verify_xxh128(const source &src, const digest &expected, buffer scratch, trace log = {}) {
    auto actual = xxh128(src, scratch, log)??;
    if (actual != expected)
        return fail(error_code::checksum_mismatch, operation::hash, src.origin());
    return {};
}
inline std::string hex(const digest &value) {
    return std::format("{:016x}{:016x}", value.hi, value.lo);
}
}
