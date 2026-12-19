export module doro:format;
import std;
import :wire;

namespace doro::detail {
struct format_field {
    std::size_t offset, length, index, spec_start, spec_length, next_auto;
    bool automatic, dynamic;
    // A literal span with no argument (end of string or escaped brace) has index == dynamic_size.
    constexpr bool literal_only() const noexcept {
        return index == dynamic_size;
    }
};
template <std::size_t N> struct compiled_format {
    std::array<format_field, N> fields;
    bool plain;   // every field is a bare {} so values render straight from the wire
    bool dynamic; // some field takes a runtime width or precision argument
};
consteval std::vector<format_field> parse_fields(std::string_view str) {
    std::vector<format_field> fields;
    std::size_t last = 0, next = 0;
    for (std::size_t i = 0; i < str.size();) {
        if (str[i] != '{' && str[i] != '}') {
            ++i;
            continue;
        }
        if (i + 1 < str.size() && str[i] == str[i + 1]) {
            fields.push_back({last, i + 1 - last, dynamic_size});
            i += 2;
            last = i;
            continue;
        }
        const auto open = i++;
        if (i >= str.size())
            throw "invalid format: unmatched brace";
        const bool automatic = str[i] == ':' || str[i] == '}';
        std::size_t index = automatic ? next++ : 0;
        while (i < str.size() && str[i] >= '0' && str[i] <= '9')
            index = index * 10 + (str[i++] - '0');
        if (i < str.size() && str[i] == ':')
            ++i;
        const auto spec = i, seed = next;
        bool dynamic = false;
        while (i < str.size() && str[i] != '}') {
            if (str[i++] == '{') {
                dynamic = true;
                if (i < str.size() && str[i] == '}')
                    ++next;
                while (i < str.size() && str[i] != '}')
                    ++i;
                ++i;
            }
        }
        if (i >= str.size())
            throw "invalid format: unterminated field";
        fields.push_back({last, open - last, index, spec, i - spec + 1, seed, automatic, dynamic});
        last = ++i;
    }
    fields.push_back({last, str.size() - last, dynamic_size});
    return fields;
}
template <std::size_t N> struct format_draft {
    std::vector<format_field> fields;
    consteval compiled_format<N> constexpr_runtime() && {
        if (fields.size() != N)
            throw "doro format draft changed size";
        compiled_format<N> result{};
        std::ranges::copy(fields, result.fields.begin());
        result.plain = std::ranges::all_of(
            fields, [](const auto &f) { return f.literal_only() || (f.automatic && f.spec_length == 1); });
        result.dynamic = std::ranges::any_of(fields, [](const auto &f) { return f.dynamic; });
        return result;
    }
};
template <text Message> consteval format_draft<parse_fields(Message.view()).size()> parse_format() {
    return {parse_fields(Message.view())};
}
template <text Message> inline constexpr auto compiled = parse_format<Message>();
static_assert(std::same_as<decltype(compiled<"a {} b">), const compiled_format<2>>);
static_assert(compiled<"a {} b">.plain && !compiled<"{:>{}}">.plain && compiled<"{:>{}}">.dynamic);

// The format string is checked at the call site. Only the values of nested
// width/precision arguments are unknown until the consumer reads the record.
inline bool valid_extent(std::basic_format_arg<std::format_context> arg) {
    return arg.visit([](auto value) {
        if constexpr (std::integral<decltype(value)>)
            return value >= 0 && value <= std::numeric_limits<int>::max();
        else return false;
    });
}

struct batch_iterator {
    using difference_type = std::ptrdiff_t;
    output *batch;
    batch_iterator &operator*() noexcept { return *this; }
    batch_iterator &operator++() noexcept { return *this; }
    batch_iterator operator++(int) noexcept { return *this; }
    batch_iterator &operator=(char c) { batch->character(c); return *this; }
};

template<text Message> bool render_native(output &out, std::format_args args) {
    if constexpr (compiled<Message>.dynamic) {
        for (const auto &field : compiled<Message>.fields) {
            if (!field.dynamic) continue;
            auto spec = Message.view().substr(field.spec_start, field.spec_length);
            auto next = field.next_auto;
            for (auto at = spec.find('{'); at != spec.npos; at = spec.find('{')) {
                spec.remove_prefix(at + 1);
                std::size_t index = field.automatic ? next++ : 0;
                while (spec.front() != '}') {
                    index = index * 10 + (spec.front() - '0');
                    spec.remove_prefix(1);
                }
                spec.remove_prefix(1);
                if (!valid_extent(args.get(index))) return false;
            }
        }
    }
    std::vformat_to(batch_iterator{&out}, Message.view(), args);
    return true;
}
}
