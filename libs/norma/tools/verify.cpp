import std;
import norma.report;
import norma_fixtures;
using namespace norma;
using fixtures::data;

struct outcome {
    bool ok;
    error_code code{};
    operation where{};
    size at{};
    unsigned record{};
    bool operator==(const outcome &) const = default;
};
template <class T> outcome observe(const result<T> &r) {
    if (r)
        return {true};
    auto &e = r.error();
    return {false, e.code, e.where, e.at, e.record};
}
data copy_text(std::string_view s) {
    auto b = as_bytes(s);
    return data(b.begin(), b.end());
}
template <class F> bool check(std::string_view name, data b, F parse, bool require_complete = true) {
    auto run = [&](bytes input) { return observe(parse(input)); };
    if (!run(b).ok) {
        std::println("{} fixture failed", name);
        return false;
    }
    for (unsigned n = 0; n < b.size(); ++n) {
        auto cut = bytes(b).first(n);
        auto a = run(cut);
        if (a != run(cut) || (require_complete && a.ok)) {
            std::println("{} prefix {}", name, n);
            return false;
        }
    }
    unsigned seed = 0x4e4f524d;
    auto next = [&]() {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        return seed;
    };
    unsigned rejected = 0;
    for (unsigned i = 0; i < 10000; ++i) {
        auto p = next() % b.size();
        if (b.size() > 32000 && i % 2)
            p = (16 + next() % 5) * 2048 + next() % 200;
        auto old = b[p];
        b[p] = std::byte(next());
        auto a = run(b);
        if (a != run(b)) {
            std::println("{} mismatch {}", name, i);
            return false;
        }
        rejected += !a.ok;
        b[p] = old;
    }
    std::println("{} prefixes {} mutations 10000 rejected {}", name, b.size(), rejected);
    return rejected != 0;
}
result<void> write_fixtures(const path &dir) {
    std::array<std::byte, 4096> buf;
    auto cooked = fixtures::iso();
    extract(source(cooked), dir / "test.iso", buf)??;
    auto load = fixtures::workload(1100, 1024);
    extract(source(load), dir / "loading.iso", buf)??;
    auto raw = fixtures::raw(cooked, 2);
    extract(source(raw), dir / "example data.bin", buf)??;
    extract(source(as_bytes("FILE \"example data.bin\" BINARY\nTRACK 01 MODE2/2352\nINDEX 01 00:00:00\n")),
            dir / "test.cue", buf)??;
    auto t = fixtures::tim2(128), v = fixtures::vag(), e = fixtures::elf();
    extract(source(t), dir / "test.tm2", buf)??;
    extract(source(v), dir / "test.vag", buf)??;
    v.resize(48 + (1 << 20));
    fixtures::put(v, 12, 1 << 20, 4, true);
    v[49] = v[65] = std::byte{};
    extract(source(v), dir / "markers.vag", buf)??;
    extract(source(e), dir / "test.elf", buf)??;
    auto file = open_file(dir / "test.iso")??;
    std::atomic<bool> passed{true};
    auto check_reads = [&](unsigned seed) {
        for (unsigned i = 0; i < 1000; ++i) {
            auto pos = (i * 2137 + seed) % (cooked.size() - 100);
            auto bytes = file.load<100>(pos);
            if (!bytes || std::memcmp(bytes->data(), cooked.data() + pos, 100))
                passed = false;
        }
    };
    {
        std::jthread first(check_reads, 1), second(check_reads, 32);
    }
    if (!passed)
        return fail(error_code::inconsistent_metadata, operation::read);
    // A failed write must remove its private temporary file.
    if (extract(source(e), dir / "partial", {}))
        return fail(error_code::inconsistent_metadata, operation::write);
    return {};
}
int main(int argc, char **argv) {
    if (argc == 3 && std::string_view(argv[1]) == "--fixtures")
        return !write_fixtures(argv[2]);
    if (argc != 1)
        return 2;
    bool ok = true;
    ok &= check("cue", copy_text("FILE data.bin BINARY\nTRACK 01 MODE1/2352\nINDEX 01 00:00:00"),
                [](bytes b) { return cue::parse(text_view(b)); });
    ok &= check("iso", fixtures::iso(), [](bytes b) -> result<iso9660> {
        auto d = disc::from(source(b))??;
        return iso9660::mount(d);
    });
    ok &= check("path-tables", fixtures::tables(), [](bytes b) -> result<unsigned> {
        auto d = disc::from(source(b))??;
        auto fs = iso9660::mount_indexed(d, {lookup_policy::hashed})??;
        return verify_path_tables(fs, path_table_policy::require);
    });
    ok &= check("sector", fixtures::raw(data(2048), 2), [](bytes b) -> result<void> {
        auto d = disc::from(source(b), layout::mode2)??;
        std::array<std::byte, 2048> out;
        return d.read_logical(0, out);
    });
    ok &= check(
        "config", copy_text("BOOT2=cdrom0:/APP;1\nVER=2"), [](bytes b) { return system_cnf::parse(source(b)); },
        false);
    ok &= check("elf", fixtures::elf(), [](bytes b) { return elf32::open(source(b)); });
    ok &= check("tim2", fixtures::tim2(128), [](bytes b) { return tim2::open(source(b)); });
    ok &= check("vag", fixtures::vag(), [](bytes b) -> result<std::optional<vag::loop>> {
        auto clip = vag::open(source(b))??;
        std::array<std::byte, 16> scratch{};
        return clip.markers(scratch);
    });
    ok &= check("archive", data(16), [](bytes b) -> result<source> {
        cursor c(b);
        auto begin = c.read_le<size>()??;
        auto len = c.read_le<size>()??;
        auto a = archive::create(source(b), 1)??;
        auto id = a.insert(0, {0, {begin, len}, len})??;
        return a.open_stored(id);
    });
    auto b = fixtures::iso();
    for (unsigned i = 0; i < 10000; ++i) {
        unsigned start = (i * 4093) % b.size(), n = std::min<unsigned>(i % 4096, unsigned(b.size()) - start);
        auto piece = source(b).subrange({start, n});
        if (!piece)
            return 1;
        std::array<std::byte, 4096> out;
        if (!piece->read_exact(0, buffer(out).first(n / 2)) ||
            !piece->read_exact(n / 2, buffer(out).subspan(n / 2, n - n / 2)) ||
            std::memcmp(out.data(), b.data() + start, n))
            return 1;
    }
    return !ok;
}
