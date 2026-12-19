export module hoshino.settings;
import std;
import hoshino;

export namespace hoshino {
consteval unsigned setting_id(std::string_view name) {
    return fnv1a_32(name);
}
namespace settings_detail {
// The type tag. Its values are stored in saves: change nothing here without a migration.
consteval unsigned durable_hash(std::meta::info type) {
    using namespace std::meta;
    auto t=dealias(remove_cv(type));
    unsigned hash=unsigned(size_of(t));
    auto mix=[&](unsigned x) {hash=(hash^x)*16777619u;};
    if(is_array_type(t)) { mix(1); mix(durable_hash(remove_extent(t))); }
    else if(reflection::is_std_array(t)) {
        mix(1); mix(durable_hash(template_arguments_of(t)[0]));
    } else if(is_class_type(t)) {
        mix(2);
        auto members=nonstatic_data_members_of(t,access_context::unprivileged());
        if(nonstatic_data_members_of(t,access_context::unchecked()).size()!=members.size())
            throw "hoshino: durable value has hidden fields or padding";
        for(auto m:members) {
            mix(setting_id(identifier_of(m)));
            mix(durable_hash(type_of(m)));
        }
    } else if(is_enum_type(t)) {
        mix(3); mix(durable_hash(underlying_type(t)));
        mix(setting_id(identifier_of(t)));
    } else
        mix(is_floating_point_type(t)?4u:is_signed_type(t)?5u:6u);
    return hash;
}
}
// Durable values follow hoshino's byte-image rules: numbers, enums and padding-free records of
// them, with no bool, pointers, bases or bit-fields.
consteval unsigned durable_type(std::meta::info type) {
    using enum wire_fault;
    const auto found=wire_check(type,{.require_marker=false});
    match(found.fault) {
        case none => {}
        case base => throw "hoshino: durable values cannot have base classes";
        case bit_field => throw "hoshino: durable values cannot have bit-fields";
        case padding => throw "hoshino: durable value has hidden fields or padding";
        case _ => throw "hoshino: expected numeric data in a durable field";
    };
    return settings_detail::durable_hash(type);
}
template<class T,unsigned Version> struct settings {
    static_assert(Version && std::is_trivially_copyable_v<T> && std::is_aggregate_v<T>);
    // Fields are read from T's own members only, so base members would silently drop out of saves.
    static_assert(std::meta::bases_of(^^T,std::meta::access_context::unchecked()).empty(),
                  "hoshino: durable values cannot have base classes");
    static constexpr auto fields=std::define_static_array(std::meta::nonstatic_data_members_of(
        ^^T,std::meta::access_context::unprivileged()));
    static_assert(fields.size() && fields.size()<=256);
    consteval {
        using namespace std::meta;
        std::array<unsigned,fields.size()> ids{};
        for(unsigned i=0;i<fields.size();++i) {
            auto f=fields[i];
            if(is_bit_field(f)) reflection::reject("hoshino: durable values cannot have bit-fields",f);
            ids[i]=setting_id(identifier_of(f));
            for(unsigned j=0;j<i;++j) if(ids[i]==ids[j])
                reflection::reject(std::format("hoshino: duplicate setting id for {} and {}",
                                               identifier_of(fields[j]),identifier_of(f)),f);
        }
    }
    static constexpr unsigned magic=0x31444946u;
    static constexpr std::size_t bytes=[] consteval {
        std::size_t n=12;
        for(auto f:fields) n+=12+std::meta::size_of(std::meta::type_of(f));
        return n;
    }();
    using image=std::array<std::byte,bytes>;
    static image save(const T& value) noexcept {
        image out{};
        byte_writer<> w(out); // sized exactly by `bytes`, so no put can fail
        (void)w.put(magic);(void)w.put(Version);(void)w.put(unsigned(fields.size()));
        template for(constexpr auto f:fields) {
            (void)w.put(setting_id(std::meta::identifier_of(f)));
            (void)w.put(durable_type(std::meta::type_of(f)));
            (void)w.put(unsigned(sizeof(value.[:f:])));
            (void)w.put(value.[:f:]);
        }
        return out;
    }
    static result<T> load(std::span<const std::byte> in) noexcept {
        auto bad=std::unexpected(std::make_error_code(std::errc::invalid_argument));
        byte_reader<> r(in);
        auto get=[&]{ return r.take<unsigned>().value_or(0u); };
        if(in.size()<12 || get()!=magic || get()!=Version) return bad;
        const auto count=get();
        std::array<unsigned,256> seen;
        if(count>seen.size()) return bad;
        T out{};
        for(unsigned i=0;i<count;++i) {
            if(r.remaining()<12) return bad;
            const auto id=get(),type=get(),n=get();
            if(!n || n>r.remaining() || std::find(seen.begin(),seen.begin()+i,id)!=seen.begin()+i) return bad;
            seen[i]=id;
            const auto value=r.read_bytes(n).value_or(std::span<const std::byte>{});
            consteval {
                using namespace std::meta;
                auto arm = [](info f) {
                    auto key = reflect_constant(setting_id(identifier_of(f)));
                    auto kind = reflect_constant(durable_type(type_of(f)));
                    return ^^{ case $key => {
                        if (type != $kind || n != sizeof(out.$f)) return bad;
                        std::memcpy(&out.$f, value.data(), n); // n == sizeof, checked above; fields may be arrays
                    } };
                };
                // Unknown IDs are skipped: a newer build's fields.
                queue_injection(^^{ match (id) { ${fields | std::views::transform(arm)...; ^^{}} case _ => {} } });
            }
        }
        if(r.remaining()) return bad;
        return out;
    }
};
// The schema image in a hoshino::envelope whose magic is the four-byte type Tag.
template <class T, unsigned Version, std::uint32_t Tag, class Schema = settings<T, Version>> struct signed_settings {
    using schema = Schema;
    using frame = envelope<Tag, 1>;
    using image = std::array<std::byte, frame::size_for(schema::bytes)>;
    static constexpr std::uint32_t tag = Tag;

    static constexpr bool check_valid(const T &v) noexcept {
        if constexpr (requires { { v.valid() } -> std::convertible_to<bool>; }) return v.valid();
        else return true;
    }
    static result<image> encode(const T &value) noexcept {
        if (!check_valid(value))
            return std::unexpected(std::make_error_code(std::errc::invalid_argument));
        const auto data = schema::save(value);
        image out{};
        (void)frame::write(out, data);
        return out;
    }
    static result<T> decode(std::span<const std::byte> data) noexcept {
        if (data.size() < 32 || data.size() > std::max<std::size_t>(8192, sizeof(image)) || !frame::recognizes(data))
            return std::unexpected(std::make_error_code(std::errc::invalid_argument));
        auto payload = (frame::open(data)??).payload;
        auto value = schema::load(payload)??;
        if (!check_valid(value))
            return std::unexpected(std::make_error_code(std::errc::invalid_argument));
        return value;
    }

};

template <class Setting> struct options_catalog {
    consteval void on_complete(std::meta::info cls) const {
        using namespace std::meta;
        std::vector<Setting> seen;
        for (auto field : nonstatic_data_members_of(cls, access_context::unprivileged())) {
            auto tag = annotation_of<Setting>(field);
            if (!tag) continue;
            for (const auto &prior : seen)
                if (prior.tab == tag->tab && prior.row == tag->row)
                    reflection::reject("hoshino::options_catalog: duplicate row on one page", field);
            seen.push_back(*tag);
        }
    }
};
template <class Prefs> struct options {
    static consteval std::meta::info setting_type() {
        using namespace std::meta;
        for (auto a : annotations_of(^^Prefs)) {
            auto t = type_of(a);
            if (has_template_arguments(t) && template_of(t) == ^^options_catalog) return template_arguments_of(t)[0];
        }
        throw "hoshino::options: annotate the record with [[=hoshino::options_catalog<Setting>{}]]";
    }
    using setting = [:setting_type():];
    static constexpr auto fields = std::define_static_array(std::meta::members_with<setting>(^^Prefs));
    static constexpr std::size_t count = fields.size();
    using tab_type = std::remove_cvref_t<decltype(setting{}.tab)>;
    static constexpr std::size_t tabs = std::meta::enumerators_of(^^tab_type).size();
    template <std::meta::info F> static constexpr setting info_of =
        *std::meta::annotation_of<setting>(F);

    using page = std::inplace_vector<unsigned, count>;
    struct catalog {
        std::array<setting, count> entries{};
        page pages[2][tabs]{}; // [guest][tab]: indices into entries, by row
        constexpr const page &of(tab_type tab, bool guest = false) const noexcept { return pages[guest][unsigned(tab)]; }
    };
    static consteval catalog build() {
        catalog out{};
        std::size_t i = 0;
        template for (constexpr auto f : fields) out.entries[i++] = info_of<f>;
        for (bool guest : {false, true})
            for (unsigned k = 0; k < count; ++k) {
                const auto &e = out.entries[k];
                if (guest && e.owner) continue;
                auto &p = out.pages[guest][unsigned(e.tab)];
                auto at = std::ranges::upper_bound(p, e.row, {}, [&](unsigned j) { return out.entries[j].row; });
                p.insert(at, k);
            }
        return out;
    }
    static constexpr catalog table = build();

    // visit(setting, member) for every entry, in field order.
    static constexpr void visit(auto &prefs, auto &&f) {
        template for (constexpr auto m : fields) f(info_of<m>, prefs.[:m:]);
    }
    // visit(setting, member) for the entry at `index` in table.entries; out of range does nothing.
    static constexpr void dispatch(auto &prefs, unsigned index, auto &&f) {
        unsigned i = 0;
        template for (constexpr auto m : fields) {
            if (i++ == index) f(info_of<m>, prefs.[:m:]);
        }
    }
    // Every numeric or enum entry lies in its [low, high].
    static constexpr bool in_range(const Prefs &prefs) noexcept {
        bool ok = true;
        visit(prefs, [&](const setting &s, const auto &value) {
            using V = std::remove_cvref_t<decltype(value)>;
            if constexpr (std::is_integral_v<V> || std::is_enum_v<V>) {
                const auto v = static_cast<std::uint64_t>(value);
                ok = ok && v >= s.low && v <= s.high;
            }
        });
        return ok;
    }
};

namespace save {
namespace fs = std::filesystem;
// A regular file exists; anything else at the path (a directory, a link) is refused.
inline result<bool> exists(const fs::path &p) {
    std::error_code ec;
    auto st = fs::symlink_status(p, ec);
    if (st.type() == fs::file_type::not_found) return false;
    if (ec) return std::unexpected(ec);
    if (!fs::is_regular_file(st)) return std::unexpected(std::make_error_code(std::errc::invalid_argument));
    return true;
}
// Reads and decodes a signed_settings file (at most 8 KiB).
template <class Codec> auto read(const fs::path &p) -> decltype(Codec::decode(std::span<const std::byte>{})) {
    std::array<std::byte, 8192> bytes;
    auto n = win32::read_file(p, bytes)??;
    return Codec::decode(std::span(bytes).first(n));
}
// Encodes and atomically replaces a file, creating its directory.
template <class Codec, class T> result<void> publish(const fs::path &p, const T &value) {
    auto image = Codec::encode(value)??;
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    if (ec) return std::unexpected(ec);
    return win32::publish_file(p, image);
}

template <class Store> class service {
public:
    using request = typename Store::request;
    using reply = typename Store::reply;
    explicit service(Store store) : files(std::move(store)), worker([this] { run(); }) {}
    ~service() {
        state.wait(queued);
        state.store(stop);
        state.notify_one();
    }
    // False while a request is pending or its reply has not been polled.
    bool submit(const request &value) noexcept {
        if (state.load() != idle) return false;
        job = value;
        state.store(queued);
        state.notify_one();
        return true;
    }
    bool poll(reply &r) noexcept {
        if (state.load() != ready) return false;
        r = done;
        state.store(idle);
        return true;
    }
    bool busy() const noexcept { return state.load() != idle; }
    // The menu side writes only the request, the worker only the reply; `state` hands each over.
    static consteval bool check_handoff() {
        return shared_access(^^produce, ^^consume, {^^service::state, ^^service::job, ^^service::done},
                             {^^service::job}, {^^service::done});
    }

private:
    enum phase { idle, queued, ready, stop };
    Store files;
    request job{};
    reply done{};
    std::atomic<phase> state{idle};
    std::jthread worker;
    static void execute_into(const Store &store, const request &q, result<reply> &out) { out = store.execute(q); }
    // One request's work, once state is queued.
    void serve() {
        result<reply> outcome = std::unexpected(std::error_code{});
        // The store's file work: it reads the request and its own configuration and writes the result.
        [[=std::meta::effects::accounted{std::meta::effects::performs{
            effect_class::allocate | effect_class::deallocate | effect_class::io | effect_class::blocking |
            effect_class::throws} + std::meta::effects::writes_param{2}}]] execute_into(files, job, outcome);
        done = outcome ? *outcome : reply{outcome.error()};
        state.store(ready);
        state.notify_all();
    }
    void run() {
        for (;;) {
            auto s = state.load();
            if (s == stop) return;
            if (s != queued) {
                state.wait(s);
                continue;
            }
            serve();
        }
    }
    static void produce(service &s) noexcept {
        (void)s.submit(request{});
        reply r{};
        (void)s.poll(r);
    }
    static void consume(service &s) noexcept {
        if (s.state.load() == queued) s.serve();
    }
};
}
}
