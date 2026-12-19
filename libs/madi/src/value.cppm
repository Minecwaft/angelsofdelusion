export module madi:value;
import hoshino;
import std;

export namespace madi {
using hoshino::text_buffer;
template <class T> constexpr void print(text_buffer &out, const T &value) { hoshino::format_value(out, value); }
}

namespace madi::detail {
using printer_fn = void (*)(const void *, text_buffer &) noexcept;
template <class T> void print_erased(const void *p, text_buffer &out) noexcept {
    hoshino::format_value(out, *static_cast<const std::remove_cvref_t<T> *>(p));
}
}
