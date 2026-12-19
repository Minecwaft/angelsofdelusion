export module hoshino_tests.binary;
import std;
import hoshino;
import hoshino.settings;
import madi;

namespace hoshino_tests::binary {
struct header {
    std::uint16_t le;
    [[=hoshino::big_endian{}]] std::uint32_t be;
    [[=hoshino::dual_endian{}]] std::uint16_t both;
    std::uint8_t tail[3];
};
static_assert(hoshino::encoded_size<header>() == 2 + 4 + 4 + 3);
consteval { hoshino::check_record(^^header, 13); }

struct placed {
    [[=hoshino::at{8}]] float scale;
    [[=hoshino::at{0}]] std::uint16_t id;
    [[=hoshino::at{12}]] std::array<float, 2> span;
    [[=hoshino::at{2}, =hoshino::big_endian{}]] std::uint16_t flags;
};

struct marker {};
struct [[=marker{}]] good { std::uint32_t a; std::uint16_t b; std::uint16_t c; };
struct [[=marker{}]] padded { std::uint8_t a; std::uint32_t b; };
struct unmarked { std::uint32_t a; };
constexpr hoshino::wire_policy policy{.marker = ^^marker};
static_assert(hoshino::wire_violation(^^good, policy).empty());
static_assert(!hoshino::wire_violation(^^padded, policy).empty());
static_assert(!hoshino::wire_violation(^^unmarked, policy).empty());
static_assert(!hoshino::wire_violation(^^bool, policy).empty());
static_assert(hoshino::wire_violation(^^hoshino::handle<good>, policy).empty());
static_assert(hoshino::wire_violation(^^std::array<good, 2>, policy).empty());
static_assert(hoshino::wire_check(^^padded, policy).fault == hoshino::wire_fault::padding);
static_assert(hoshino::wire_check(^^int *, policy).fault == hoshino::wire_fault::pointer);
static_assert(hoshino::wire_check(^^good[2], {.marker = ^^marker, .forbidden = ^^good}).fault == hoshino::wire_fault::forbidden);
static_assert(hoshino::fingerprint_of(^^good) == hoshino::type_fingerprint<good>);

struct prefs { std::uint32_t volume = 7; std::int16_t pan = -2; std::uint16_t reserved = 0; };
struct v1 { std::uint32_t a; };
enum class tab { sound, input };
struct entry { tab tab; unsigned row, low = 0, high = 1; bool owner = false; };
struct [[=hoshino::options_catalog<entry>{}]] knobs {
    [[=entry{tab::input, 1}]] unsigned invert{};
    [[=entry{tab::sound, 0, 0, 10}]] unsigned volume{5};
    unsigned hidden{};
    [[=entry{tab::input, 0, 1, 20, true}]] unsigned speed{10};
};
using knob_options = hoshino::options<knobs>;
static_assert(knob_options::count == 3);
static_assert(knob_options::table.of(tab::input).size() == 2 && knob_options::table.of(tab::input)[0] == 2);
static_assert(knob_options::table.of(tab::input, true).size() == 1 && knob_options::table.of(tab::sound)[0] == 1);
enum class tint { red, blue };
struct swatch { tint t; int n; };
consteval std::string formatted(const auto &v, hoshino::format_options o = {}) {
    char storage[128];
    hoshino::text_buffer out{storage, sizeof storage};
    hoshino::format_value(out, v, o);
    return std::string(out.view());
}
static_assert(formatted(swatch{tint::blue, -12}) == "swatch{t=tint::blue, n=-12}");
static_assert(formatted(tint(7)) == "tint(7)" && formatted(tint(7), hoshino::bare_format) == "7");
static_assert(formatted(std::string_view("a\"b")) == "\"a\\\"b\"" && formatted("ab", hoshino::bare_format) == "ab");
struct v2 { std::uint32_t b; };
enum class e1 : std::uint8_t { x, y };
static_assert(hoshino::type_fingerprint<v1> != hoshino::type_fingerprint<v2>);
static_assert(hoshino::type_fingerprint<v1, e1> != hoshino::type_fingerprint<v1>);
}

export namespace hoshino_tests::binary {

[[=madi::Suite{"binary", "records round-trip through every byte order and reject a dual mismatch"}]] void records() {
    std::array<std::byte, 13> buffer{};
    hoshino::byte_writer out(buffer);
    madi::REQUIRE!(out.record(header{0x0102, 0x03040506, 0x0708, {9, 10, 11}}).has_value() && out.remaining() == 0);
    madi::EXPECT!(buffer[2] == std::byte{3} && buffer[5] == std::byte{6}); // big-endian field
    madi::EXPECT!(buffer[6] == std::byte{8} && buffer[8] == std::byte{7}); // dual: le then be
    hoshino::byte_reader in(buffer);
    auto h = in.record<header>();
    madi::REQUIRE!(h.has_value() && in.remaining() == 0);
    madi::EXPECT!(h->le == 0x0102 && h->be == 0x03040506 && h->both == 0x0708 && h->tail[2] == 11);
    buffer[8] = std::byte{0};
    hoshino::byte_reader broken(buffer);
    madi::EXPECT!(!broken.record<header>() && broken.position() == 0);
}

[[=madi::Suite{"binary", "placed records read members at their offsets and fail past the end"}]] void placed_records() {
    std::array<std::byte, 20> buffer{};
    const std::uint16_t id = 7;
    const float scale = 1.5f, span[]{2.f, -3.f};
    std::memcpy(buffer.data(), &id, sizeof id);
    buffer[2] = std::byte{1};
    buffer[3] = std::byte{2};
    std::memcpy(buffer.data() + 8, &scale, sizeof scale);
    std::memcpy(buffer.data() + 12, span, sizeof span);
    hoshino::byte_reader in(buffer);
    auto p = in.record<placed>();
    madi::REQUIRE!(p.has_value());
    madi::EXPECT!(p->id == 7 && p->flags == 0x0102 && p->scale == 1.5f && p->span[1] == -3.f);
    madi::EXPECT!(in.position() == 4); // after the last member read (flags)
    hoshino::byte_reader short_input{std::span(buffer).first(16)};
    madi::EXPECT!(!short_input.record<placed>() && short_input.position() == 0);
}

[[=madi::Suite{"binary", "bounds, tables, text and reserved headers"}]] void bounds() {
    constexpr std::array<std::byte, 8> bytes{std::byte{'a'}, std::byte{'b'}, std::byte{0}, std::byte{'c'},
                                             std::byte{' '}, std::byte{' '}, std::byte{1}, std::byte{2}};
    hoshino::byte_reader in(bytes);
    madi::EXPECT!(in.terminated(8).value() == "ab" && in.fixed(3).value() == "c");
    madi::EXPECT!(!in.take<std::uint32_t>() && in.position() == 6);
    madi::EXPECT!(in.element(1, 1).value()[0] == std::byte{2} && !in.element(2, 1) && !in.element(0, 0));
    madi::EXPECT!(!in.advance(3) && in.advance(-6) && in.position() == 0 && !in.advance(-1));
    std::array<std::byte, 6> out{};
    hoshino::byte_writer w(out);
    auto slot = w.reserve(2);
    madi::REQUIRE!(slot && w.put(std::uint32_t{7}) && !w.put(std::uint8_t{1}));
    madi::EXPECT!(w.size() == 6 && w.written().size() == 6);
}

[[=madi::Suite{"binary", "envelopes detect corruption, wrong formats and newer revisions"}]] void envelopes() {
    using v2_format = hoshino::envelope<0x31564e45u, 2>;
    using v1_format = hoshino::envelope<0x31564e45u, 1>;
    const std::array payload{std::byte{1}, std::byte{2}, std::byte{3}};
    std::array<std::byte, v2_format::size_for(3)> image{};
    madi::REQUIRE!(v2_format::write(image, payload).has_value());
    auto opened = v2_format::open(image);
    madi::REQUIRE!(opened && opened->version == 2 && std::ranges::equal(opened->payload, payload));
    madi::EXPECT!(!v1_format::open(image)); // written by a newer revision
    madi::EXPECT!(!hoshino::envelope<0x32564e45u, 2>::open(image) && v2_format::recognizes(image));
    image[17] ^= std::byte{1};
    madi::EXPECT!(!v2_format::open(image));
    madi::EXPECT!(!v2_format::open(std::span(image).first(10)));
}
[[=madi::Suite{"binary", "signed settings write envelopes and reject pre-envelope framing"}]] void settings_frames() {
    using codec = hoshino::signed_settings<prefs, 1, 0x53465250u>;
    auto image = codec::encode(prefs{9, 3});
    madi::REQUIRE!(image.has_value() && codec::frame::open(*image).has_value());
    madi::EXPECT!(codec::decode(*image)->volume == 9);
    const auto body = codec::schema::save(prefs{11, -4});
    std::vector<std::byte> legacy(4 + body.size() + 16);
    const std::uint32_t tag = codec::tag;
    std::memcpy(legacy.data(), &tag, 4);
    std::ranges::copy(body, legacy.begin() + 4);
    const auto digest = hoshino::state_hash128(std::span(legacy).first(legacy.size() - 16));
    std::memcpy(legacy.data() + legacy.size() - 16, &digest, 16);
    madi::EXPECT!(!codec::decode(legacy));
}
[[=madi::Suite{"delta", "sparse and block XOR codecs round-trip and reject malformed input"}]] void deltas() {
    madi::EXPECT!(hoshino::tail_mask(0) == 0 && hoshino::tail_mask(3) == 7 && hoshino::tail_mask(64) == ~0ull &&
                  hoshino::tail_mask(1000) == ~0ull);
    std::vector<std::byte> base(5000), next(5000);
    for (std::size_t i = 0; i < base.size(); ++i) base[i] = next[i] = std::byte(i * 7);
    next[3] ^= std::byte{1};
    next[4999] ^= std::byte{9};
    std::vector<std::byte> sparse(hoshino::delta::sparse_bound(base.size())), scalar(sparse.size());
    const auto n = hoshino::delta::sparse_encode(base, next, sparse);
    madi::REQUIRE!(n.has_value());
    madi::EXPECT!(*n == hoshino::delta::reference::sparse_encode(base, next, scalar) &&
                  std::ranges::equal(std::span(sparse).first(*n), std::span(scalar).first(*n)));
    std::vector<std::byte> out(base.size());
    madi::EXPECT!(hoshino::delta::sparse_decode(base, std::span(sparse).first(*n), out).has_value() && out == next);
    madi::EXPECT!(!hoshino::delta::sparse_decode(base, std::span(sparse).first(*n - 1), out));
    std::vector<std::byte> block(hoshino::delta::block_bound(base.size(), next.size() + 70));
    next.resize(5070, std::byte{5});
    const auto m = hoshino::delta::block_encode(base, next, block);
    madi::REQUIRE!(m.has_value());
    std::vector<std::byte> image = base;
    image.resize(next.size());
    madi::EXPECT!(hoshino::delta::block_apply(image, base.size(), std::span(block).first(*m)) == next.size() && image == next);
    madi::EXPECT!(!hoshino::delta::block_apply(image, base.size() + 1, std::span(block).first(*m)));
}
[[=madi::Suite{"format", "runtime integers and hex match constant evaluation"}]] void format_runtime() {
    char storage[64];
    hoshino::text_buffer out{storage, sizeof storage};
    hoshino::format_value(out, std::array{-1234567890123ll, 0ll, 42ll});
    hoshino::format_value(out, reinterpret_cast<const int *>(0xabcdef0));
    madi::EXPECT!(out.view() == "[-1234567890123, 0, 42]0xABCDEF0");
}
[[=madi::Suite{"settings", "options catalogs dispatch by index and check ranges"}]] void options_catalog() {
    knobs k{};
    unsigned seen = 0;
    knob_options::dispatch(k, 2, [&](const entry &e, unsigned &v) { seen = e.high; v = 15; });
    madi::EXPECT!(seen == 20 && k.speed == 15 && knob_options::in_range(k));
    k.volume = 11;
    madi::EXPECT!(!knob_options::in_range(k));
}
struct echo_store {
    struct request { unsigned value; };
    struct reply { std::error_code error{}; unsigned value{}; };
    hoshino::result<reply> execute(request r) const {
        if (!r.value) return std::unexpected(std::make_error_code(std::errc::invalid_argument));
        return reply{{}, r.value * 2};
    }
};
static_assert(hoshino::save::service<echo_store>::check_handoff());
[[=madi::Suite{"settings", "the save service runs one request at a time on its worker"}]] void save_service() {
    hoshino::save::service<echo_store> files{echo_store{}};
    echo_store::reply r{};
    madi::REQUIRE!(files.submit({21}));
    madi::EXPECT!(!files.submit({1}));
    while (!files.poll(r)) std::this_thread::yield();
    madi::EXPECT!(r.value == 42 && !r.error);
    madi::REQUIRE!(files.submit({0}));
    while (!files.poll(r)) std::this_thread::yield();
    madi::EXPECT!(r.error == std::errc::invalid_argument);
}
}
