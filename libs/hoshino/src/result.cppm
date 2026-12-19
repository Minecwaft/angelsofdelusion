export module hoshino:result;
import std;

export namespace hoshino {
template <class T, class E = std::error_code> using result = std::expected<T, E>;
template<class Error, class Native> struct failure {
    Error code;
    Native native{};
    std::string_view where{};
};

struct observed_check {
    bool ok;
    std::string_view expr;
};
template <class T> __macro check(T &&expr) {
    auto text = std::meta::str_lit(std::meta::source_text_of(expr));
    return ^^{ ::hoshino::observed_check{bool($expr), $text} };
}
}
