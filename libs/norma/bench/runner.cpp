import std;
import norma.report;
import norma.bench;
import norma_fixtures;
import madi.bench;
import hoshino;
import hoshino.zip;

namespace bench {
using namespace norma;
using sv = std::string_view;
using fixtures::data;
struct fixture {
    data iso = fixtures::iso(), raw = fixtures::raw(iso, 2), texture = fixtures::tim2(16), audio = fixtures::vag();
    result<disc> d = disc::from(source(raw), layout::mode2);
    result<iso9660> fs = iso9660::mount(*d);
    std::array<std::byte, 4096> scratch;
};
[[=madi::bench::Benchmark{"norma", "sectors"}]] void sectors(fixture &f) {
    auto r = f.d->read_logical(2047, f.scratch);
    madi::bench::do_not_optimize!(r);
}
[[=madi::bench::Benchmark{"norma", "mount"}]] void mount(fixture &f) {
    auto r = iso9660::mount(*f.d);
    madi::bench::do_not_optimize!(r);
}
[[=madi::bench::Benchmark{"norma", "lookup"}]] void lookup(fixture &f) {
    auto r = f.fs->find("/SUB/A.BIN");
    madi::bench::do_not_optimize!(r);
}
[[=madi::bench::Benchmark{"norma", "tim2"}]] void texture(fixture &f) {
    auto r = tim2::open(source(f.texture));
    madi::bench::do_not_optimize!(r);
}
[[=madi::bench::Benchmark{"norma", "vag"}]] void audio(fixture &f) {
    auto r = vag::open(source(f.audio));
    madi::bench::do_not_optimize!(r);
}
struct adpcm_fixture {
    std::array<std::byte, 16> data{std::byte{0x24}, {}, std::byte{0x7f}};
    spu2::history state[2]{};
};
[[=madi::bench::Benchmark{"norma", "adpcm-frame"}]] void frame(adpcm_fixture &f) {
    auto result = spu2::decode_frame(f.data, f.state[0]);
    madi::bench::do_not_optimize!(result);
}
[[=madi::bench::Benchmark{"norma", "adpcm-sequential"}]] void sequence(adpcm_fixture &f) {
    for (unsigned i = 0; i < 128; ++i) {
        auto result = spu2::decode_frame(f.data, f.state[0]);
        madi::bench::do_not_optimize!(result);
    }
}
[[=madi::bench::Benchmark{"norma", "adpcm-stereo-32KiB"}]] void stereo_chunk(adpcm_fixture &f) {
    for (unsigned i = 0; i < 4096; ++i) {
        auto result = spu2::decode_frame(f.data, f.state[i % 2]);
        madi::bench::do_not_optimize!(result);
    }
}
[[=madi::bench::Benchmark{"norma", "digest"}]] void hash(fixture &f) {
    auto r = xxh128(source(f.iso), f.scratch);
    madi::bench::do_not_optimize!(r);
}

// All four paths compute the same ZIP (IEEE) checksum over 64 KiB.
struct crc_fixture {
    std::array<std::byte, 65536> data{};
    crc_fixture() {
        for (unsigned i = 0; i < data.size(); ++i) data[i] = std::byte(i * 71 + i / 13);
    }
};
[[=madi::bench::Benchmark{"norma", "zip_crc_table"}]] void zip_table(crc_fixture &f) {
    auto sum = ~hoshino::crc::bytes<0xedb88320u>(~0u, f.data.data(), f.data.size());
    madi::bench::do_not_optimize!(sum);
}
[[=madi::bench::Benchmark{"norma", "zip_crc_auto"}]] void zip_auto(crc_fixture &f) {
    unsigned crc = ~0u;
    for (auto byte : f.data) {
        crc ^= std::to_integer<unsigned>(byte);
        for (unsigned i = 0; i != 8; ++i)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
    }
    auto sum = ~crc;
    madi::bench::do_not_optimize!(sum);
}
[[=madi::bench::Benchmark{"norma", "zip_crc_clmul"}]] void zip_words(crc_fixture &f) {
    auto sum = ~hoshino::crc::words<0xedb88320u>(~0u, f.data.data(), f.data.size());
    madi::bench::do_not_optimize!(sum);
}
[[=madi::bench::Benchmark{"norma", "zip_crc_fold"}]] void zip_fold(crc_fixture &f) {
    auto sum = hoshino::zip::crc32(f.data);
    madi::bench::do_not_optimize!(sum);
}

struct catalog_fixture {
    result<archive> inventory = archive::create({}, 3801, {}, archive_lookup::hashed);
    catalog_fixture() {
        for (unsigned i = 0; i < 3801; ++i) {
            auto id = inventory->insert(i, {i + 1, {0, 0}, 0});
            if (!id) {
                inventory = std::unexpected(id.error());
                return;
            }
        }
    }
};
[[=madi::bench::Benchmark{"norma", "report_archive"}]] void enumerate(catalog_fixture &f) {
    size total = 0;
    for (unsigned i = 1; i <= 3801; ++i) {
        auto id = f.inventory->find(i);
        total += f.inventory->describe(*id)->key;
    }
    madi::bench::do_not_optimize!(total);
}
[[=madi::bench::Benchmark{"norma", "report_coverage"}]] void account() {
    coverage map(4096ull * 2048);
    for (unsigned i = 0; i < 4096; ++i) {
        auto ok = map.claim({size(i * 117 % 4096) * 2048, 1984}, i);
        if (!ok)
            return;
    }
    auto totals = map.visit([](byte_range, const auto &) {});
    madi::bench::do_not_optimize!(totals);
}
[[=madi::bench::Benchmark{"norma", "report_format"}]] void format_rows() {
    size n = 0;
    auto w_sink = [&](bytes b) -> result<void> {
        n += b.size();
        return {};
    };
    report_text w(w_sink);
    for (unsigned i = 0; i < 4096; ++i)
        w.row("  {:6}    {:012X}    {:>14}   /DIR/FILE{:06}.BIN;1", i, i * 2048, decimal(1984), i);
    auto ok = w.finish();
    madi::bench::do_not_optimize!(ok);
    madi::bench::do_not_optimize!(n);
}
template <class A, class B> bool pair(sv label, size amount, A a, B b) {
    auto av = a(), bv = b();
    if (av != bv) {
        std::println("mismatch {}", label);
        return false;
    }
    auto ca = [&] {
        madi::bench::clobber!();
        auto v = a();
        madi::bench::do_not_optimize!(v);
    };
    auto cb = [&] {
        madi::bench::clobber!();
        auto v = b();
        madi::bench::do_not_optimize!(v);
    };
    auto x = madi::bench::count(ca), y = madi::bench::count(cb);
    if (!x || !y || !x->allocations_tracked || !y->allocations_tracked)
        return false;
    auto r = madi::bench::measure_pair(ca, cb,
                                    madi::bench::adaptive{.epochs = 31,
                                                       .min_time = std::chrono::microseconds(500),
                                                       .max_time = std::chrono::seconds(60),
                                                       .resamples = 4096});
    if (!r || r->subject.epochs != 31)
        return false;
    auto &l = r->baseline;
    auto &h = r->subject;
    std::println("{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{}", label, amount, l.ns_per_op, h.ns_per_op,
                 l.p95_ns, h.p95_ns, l.max_ns, h.max_ns, r->ratio_ci_low, r->ratio_ci_high, x->allocations,
                 y->allocations, x->allocated_bytes, y->allocated_bytes, x->thread_cycles, y->thread_cycles,
                 x->context_switches, y->context_switches);
    return true;
}
bool indices(unsigned count) {
    std::vector<std::string> names;
    std::vector<unsigned> ids;
    auto map = hoshino::bounded_map<unsigned, unsigned>::open(count);
    if (!map)
        return false;
    for (unsigned i = 0; i < count; ++i) {
        names.push_back(std::format("ASSET{:05}", i));
        ids.push_back(i * 19);
        if (!map->insert(i * 19, i))
            return false;
    }
    auto key = names.back();
    auto query = ids.back();
    auto linear = [&] { return std::find(names.begin(), names.end(), key) - names.begin(); };
    auto sorted = [&] { return std::lower_bound(names.begin(), names.end(), key) - names.begin(); };
    auto sparse = [&] { return std::find(ids.begin(), ids.end(), query) - ids.begin(); };
    auto indexed = [&] { return std::lower_bound(ids.begin(), ids.end(), query) - ids.begin(); };
    auto hashed = [&] { return std::ptrdiff_t(*map->find(query)); };
    // Regular numeric IDs are a separate workload from arbitrary sparse keys.
    auto dense = [&] { return std::ptrdiff_t(query / 19); };
    return pair(std::format("names-{}", count), 0, linear, sorted) &&
           pair(std::format("sparse-{}", count), 0, sparse, indexed) &&
           pair(std::format("hash-{}", count), 0, indexed, hashed) &&
           pair(std::format("dense-{}", count), 0, sparse, dense);
}
bool readers() {
    data bytes_in(1 << 20);
    for (unsigned i = 0; i < bytes_in.size(); ++i)
        bytes_in[i] = std::byte(i * 17);
    source src(bytes_in);
    auto raw = fixtures::raw(bytes_in, 2);
    auto d = disc::from(source(raw), layout::mode2);
    if (!d)
        return false;
    data scratch(1 << 20), other(1 << 20);
    auto scalar = [&](bool big) {
        cursor c(bytes_in);
        size sum = 0;
        for (unsigned i = 0; i < 1024; ++i)
            sum += big ? *c.read_be<unsigned>() : *c.read_le<unsigned>();
        return sum;
    };
    auto batch = [&](bool big) {
        cursor c(bytes_in);
        size sum = 0;
        auto chunk = c.read_table(1024, 4);
        if (chunk)
            for (unsigned i = 0; i < 1024; ++i)
                sum += big ? hoshino::load_be<unsigned>(*chunk, i * 4) : hoshino::load_le<unsigned>(*chunk, i * 4);
        return sum;
    };
    if (!pair(
            "binary", 4096, [&] { return scalar(false); }, [&] { return batch(false); }) ||
        !pair("endian", 4096, [&] { return scalar(true); }, [&] { return batch(true); }))
        return false;
    for (unsigned n : {16, 2048, 4096, 262144, 1048576}) {
        auto at = n == 1048576 ? 0u : 2047u;
        auto first = [&] { return bool(d->read_logical(at, buffer(scratch).first(n))); };
        auto gather = [&] {
            // Candidate for already validated, resident raw data only.
            for (unsigned i = 0; i < n;) {
                auto p = at + i, k = std::min(n - i, 2048 - p % 2048);
                std::memcpy(other.data() + i, raw.data() + 2352 * (p / 2048) + 24 + p % 2048, k);
                i += k;
            }
            return true;
        };
        if (!pair(std::format("gather-{}", n), n, first, gather) || std::memcmp(scratch.data(), other.data(), n))
            return false;
    }
    auto read = [&](unsigned n) {
        return bool(src.stream(buffer(scratch).first(n), [](bytes b) -> result<void> {
            madi::bench::do_not_optimize!(b);
            return {};
        }));
    };
    auto digest = [&](unsigned n) { return xxh128(src, buffer(scratch).first(n)).value_or(norma::digest{}); };
    return pair(
               "sequential", src.length(), [&] { return read(4096); }, [&] { return read(262144); }) &&
           pair("xxh128", src.length(), [&] { return digest(4096); }, [&] { return digest(262144); });
}
struct inventory final : std::pmr::memory_resource {
    size live{}, peak{}, requests{}, total{};
    void *do_allocate(std::size_t bytes, std::size_t align) override {
        auto p = std::pmr::new_delete_resource()->allocate(bytes, align);
        ++requests;
        total += bytes;
        live += bytes;
        peak = std::max(peak, live);
        return p;
    }
    void do_deallocate(void *p, std::size_t bytes, std::size_t align) override {
        std::pmr::new_delete_resource()->deallocate(p, bytes, align);
        live -= bytes;
    }
    bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override { return this == &other; }
};
bool containers() {
    auto b = fixtures::tim2(16);
    auto t = tim2::open(source(b));
    if (!t)
        return false;
    auto scan = [&] {
        auto temp = tim2::open(source(b));
        return temp->picture(1)->info().total;
    };
    auto indexed = [&] { return t->picture(1)->info().total; };
    if (!pair("pictures", b.size(), scan, indexed))
        return false;
    auto cfg = fixtures::vag();
    cfg.resize(65536 + 48);
    fixtures::put(cfg, 12, 65536, 4, true);
    auto v = vag::open(source(cfg));
    if (!v)
        return false;
    auto per = [&] {
        unsigned sum = 0;
        for (unsigned i = 0; i < v->frame_count(); ++i)
            sum += *v->flags(i);
        return sum;
    };
    data payload(65536);
    auto batch = [&] {
        unsigned sum = 0;
        if (v->payload()->read_exact(0, payload))
            for (unsigned i = 1; i < payload.size(); i += 16)
                sum += std::to_integer<unsigned>(payload[i]);
        return sum;
    };
    if (!pair("frames", 65536, per, batch))
        return false;
    fixture f;
    auto prepared = f.fs->find("SUB/A.BIN");
    if (!prepared)
        return false;
    auto resolve = [&] { return f.fs->find("/sub/a.bin")->slot; };
    auto cached = [&] { return f.fs->stat(*prepared) ? prepared->slot : 0u; };
    for (unsigned depth : {1u, 32u}) {
        std::string path;
        for (unsigned i = 0; i < depth; ++i)
            path += "/folder";
        auto normalized = path;
        std::ranges::transform(normalized, normalized.begin(), hoshino::ascii::upper);
        auto folded = [&] { return hoshino::ascii::iequals(path, normalized); };
        auto prepared_key = normalized;
        auto precomputed = [&] { return prepared_key == normalized; };
        if (!pair(std::format("normalize-{}", depth), path.size(), folded, precomputed))
            return false;
    }
    inventory successful, rejected;
    reader_stats index;
    size retained{};
    {
        auto mounted = iso9660::mount(*f.d, {}, {}, &index, successful);
        if (!mounted || iso9660::mount(*f.d, limits{.depth = 1}, {}, nullptr, rejected))
            return false;
        retained = successful.live;
    }
    if (successful.live || rejected.live)
        return false;
    std::println("index-bytes,{},{},{},{},{},{},{},{},{},0,0,0,0,0,0,0,0", index.metadata_bytes, retained,
                 successful.peak, rejected.peak, successful.requests, rejected.requests, successful.total,
                 rejected.total, index.indexed_records);
    auto stats = madi::bench::count([&] {
        auto fs = iso9660::mount(*f.d);
        madi::bench::do_not_optimize!(fs);
    });
    if (!stats || stats->allocations != stats->frees)
        return false;
    auto failed = madi::bench::count([&] {
        auto fs = iso9660::mount(*f.d, limits{.depth = 1});
        madi::bench::do_not_optimize!(fs);
    });
    if (!failed || failed->allocations != failed->frees)
        return false;
    std::println("mount-audit,0,0,0,0,0,0,0,0,0,{},{},{},{},0,0,0,0", stats->allocations, failed->allocations,
                 stats->allocated_bytes, failed->allocated_bytes);
    return pair("paths", 0, resolve, cached);
}
bool file_io(const char *path) {
    auto a = open_file(path), b = detail::mapping_candidate(path);
    if (!a || !b || a->length() < 4096)
        return false;
    data x(4096), y(4096);
    auto read = [&](source &src, buffer dst) {
        unsigned seed = 13;
        for (unsigned i = 0; i < 32; ++i) {
            seed = 1664525u * seed + 1013904223u;
            if (!src.read_exact(seed % (src.length() - 4095), dst))
                return false;
            madi::bench::clobber!();
        }
        return true;
    };
    if (!read(*a, x) || !read(*b, y) || x != y)
        return false;
    return pair("warm-file", 4096 * 32, [&] { return read(*a, x); }, [&] { return read(*b, y); });
}
constexpr sv deep = "D/D/D/D/D/D/D/SPLIT";
bool directory(unsigned n) {
    auto image = fixtures::workload(n);
    auto d = disc::from(source(image));
    limits lim{.records = n + 1};
    if (!d)
        return false;
    auto build = [&](lookup_policy policy) {
        inventory mem;
        reader_stats stats;
        auto v = iso9660::mount(*d, lim, {}, &stats, mem, {policy});
        if (!v || v->records().size() != n)
            return false;
        std::println("storage-{},{},{},{},{},{},{},{}", n, unsigned(policy), stats.metadata_bytes,
                     mem.peak + v->hash_bytes(), mem.live + v->hash_bytes(), v->index_bytes(), v->hash_bytes(),
                     mem.requests);
        return true;
    };
    auto mount = [&](lookup_policy policy) {
        auto v = iso9660::mount_indexed(*d, {policy}, lim);
        return v ? v->records().size() : 0;
    };
    for (auto p : {lookup_policy::linear, lookup_policy::hashed})
        if (!build(p))
            return false;
    if (!pair(
            std::format("mount-hash-{}", n), image.size(), [&] { return mount(lookup_policy::linear); },
            [&] { return mount(lookup_policy::hashed); }))
        return false;
    auto l = iso9660::mount(*d, lim);
    auto h = iso9660::mount_indexed(*d, {lookup_policy::hashed}, lim);
    auto c = iso9660::mount_indexed(*d, {lookup_policy::hashed, 0}, lim);
    if (!l || !h || !c)
        return false;
    std::array<std::string, 8> paths{"missing", "VERS", "vers;1", std::string(deep)};
    unsigned seed = 42;
    for (unsigned i = 4; i < 8; ++i) {
        seed = seed * 1664525u + 1013904223u;
        paths[i] = std::format("a{:06}.bin", seed % (n - 11));
    }
    auto query = [&](const iso9660 &fs) {
        size sum = 0;
        for (auto &path : paths) {
            auto id = fs.find(path);
            sum = sum * 31 + (id ? id->slot : n + unsigned(id.error().code));
        }
        return sum;
    };
    if (query(*c) != query(*l))
        return false;
    auto prepared = h->find(iso_path<"D/D/D/D/D/D/D/SPLIT">);
    if (!prepared)
        return false;
    return pair(
               std::format("query-hash-{}", n), 0, [&] { return query(*l); }, [&] { return query(*h); }) &&
           pair(
               std::format("literal-{}", n), 0, [&] { return h->find(deep)->slot; },
               [&] { return h->find(iso_path<"D/D/D/D/D/D/D/SPLIT">)->slot; }) &&
           pair(
               std::format("reuse-{}", n), 0, [&] { return h->find(deep)->slot; },
               [&] { return h->stat(*prepared) ? prepared->slot : 0u; });
}
struct trial {
    result<batch_reader> reader;
    batch_plan plan{};
    const iso9660 &fs;
    data out;
    trial(const iso9660 &fs, std::span<const read_request> requests, size bytes, batch_policy policy,
          batch_limits l)
        : reader(batch_reader::open(l)), fs(fs), out(bytes) {
        if (reader)
            plan = reader->prepare(fs, requests, bytes, policy).value_or(batch_plan{});
    }
    bool run() {
        if (!reader || !plan.generation)
            return false;
        auto r = reader->execute(fs, plan, out);
        madi::bench::do_not_optimize!(out);
        return bool(r);
    }
    bool audit(sv label) {
        if (!run())
            return false;
        auto r = reader->execute(fs, plan, out);
        if (!r)
            return false;
        std::println("io-{},{},{},{},{},{},{},{}", label, r->requested_bytes, r->physical_bytes, r->logical_bytes,
                     r->source_reads, r->merged_reads, r->scratch_peak, r->prefetch_bytes);
        auto count = madi::bench::count([&] { run(); });
        return count && count->allocations_tracked && count->allocations == 0;
    }
};
bool batches(unsigned n, unsigned mode, bool shuffled) {
    auto b = fixtures::workload(1100, 1024);
    auto raw = mode ? fixtures::raw(b, mode) : data{};
    auto d = disc::from(source(mode ? raw : b), layout(mode));
    auto fs = iso9660::mount_indexed(*d, {lookup_policy::hashed});
    if (!fs)
        return false;
    std::vector<read_request> requests;
    size amount = 0;
    for (unsigned i = 0; i < n; ++i) {
        unsigned index = shuffled ? (i * 179) % n : i;
        auto id = fs->find(std::format("A{:06}.BIN", index));
        if (i % 23 == 0)
            id = fs->find(deep);
        else if (i % 19 == 1)
            id = fs->find("A000001.BIN");
        if (!id)
            return false;
        size len = i % 23 == 0 ? 4096 : i % 3 ? 2048 : 32;
        requests.push_back({*id, 0, len, amount});
        amount += len;
    }
    auto label = std::format("{}-{}-{}", n, mode, shuffled ? "shuffle" : "ordered");
    batch_limits lim{.max_requests = std::max(256u, n)};
    trial a(*fs, requests, amount, batch_policy::request_order, lim);
    trial s(*fs, requests, amount, batch_policy::lba_order, lim);
    trial m(*fs, requests, amount, batch_policy::coalesced, lim);
    if (shuffled && mode == 2) {
        auto prepare = [&](batch_policy p) {
            auto plan = a.reader->prepare(*fs, requests, amount, p);
            return bool(plan);
        };
        if (!pair(
                std::format("prepare-{}", n), 0, [&] { return prepare(batch_policy::request_order); },
                [&] { return prepare(batch_policy::coalesced); }))
            return false;
        auto reset = a.reader->prepare(*fs, requests, amount);
        if (!reset)
            return false;
        a.plan = *reset;
        lim.scratch_bytes = 16384;
        trial small(*fs, requests, amount, batch_policy::coalesced, lim);
        lim.scratch_bytes = 262144;
        if (!small.audit(std::format("small-{}", n)) || !m.run() || small.out != m.out ||
            !pair(std::format("scratch-{}", n), amount, [&] { return small.run(); }, [&] { return m.run(); }))
            return false;
    }
    if (!a.audit("request-" + label) || !s.audit("lba-" + label) || !m.audit("merged-" + label) ||
        a.out != s.out || a.out != m.out)
        return false;
    if (!pair(
            "lba-" + label, amount, [&] { return a.run(); }, [&] { return s.run(); }) ||
        !pair("merge-" + label, amount, [&] { return s.run(); }, [&] { return m.run(); }))
        return false;
    if (mode == 2 && shuffled && n == 150) {
        auto gap_limits = lim;
        gap_limits.merge_gap_bytes = 2048;
        trial gap(*fs, requests, amount, batch_policy::coalesced, gap_limits);
        if (!gap.audit("gap") || gap.out != a.out ||
            !pair("gap", amount, [&] { return m.run(); }, [&] { return gap.run(); }))
            return false;
        for (unsigned group : {4, 16, 32, 64, 128}) {
            lim.gather_sectors = group;
            lim.merge_gap_bytes = 2048;
            lim.scratch_bytes = 262144;
            trial t(*fs, requests, amount, batch_policy::coalesced, lim);
            auto id = std::format("group-{}", group);
            if (!t.audit(id) || t.out != a.out ||
                !pair(id, amount, [&] { return gap.run(); }, [&] { return t.run(); }))
                return false;
        }
    }
    return true;
}
enum class io_candidate { explicit_offset, guarded_mapping, guarded_mapping_prefetch };
bool files(const char *file) {
    auto explicit_file = open_file(file), mapped = detail::mapping_candidate(file);
    if (!explicit_file || !mapped)
        return false;
    auto a = disc::from(*explicit_file), b = disc::from(*mapped);
    if (!a || !b)
        return false;
    auto fs = iso9660::mount(*a), cached = iso9660::mount(*b);
    if (!fs || !cached)
        return false;
    std::vector<read_request> x, y;
    for (unsigned i = 0; i < 150; ++i) {
        auto name = std::format("A{:06}.BIN", i * 5);
        auto u = fs->find(name), v = cached->find(name);
        if (!u || !v)
            return false;
        x.push_back({*u, 0, 2048, 2048 * i});
        y.push_back({*v, 0, 2048, 2048 * i});
    }
    size bytes = 150 * 2048;
    trial direct(*fs, x, bytes, batch_policy::lba_order, {});
    trial warm(*cached, y, bytes, batch_policy::lba_order, {});
    trial hints(*cached, y, bytes, batch_policy::lba_order, {.prefetch = true});
    for (auto policy :
         {io_candidate::explicit_offset, io_candidate::guarded_mapping, io_candidate::guarded_mapping_prefetch}) {
        auto *t = policy == io_candidate::explicit_offset   ? &direct
                  : policy == io_candidate::guarded_mapping ? &warm
                                                            : &hints;
        bool ok = false;
        auto first = madi::bench::count([&] { ok = t->run(); });
        if (!ok || !first)
            return false;
        std::println("first-{},{},{}",
                     t == &direct ? "direct"
                     : t == &warm ? "mapped"
                                  : "hinted",
                     first->ns, first->thread_cycles);
    }
    if (!direct.audit("direct") || !warm.audit("mapped") || !hints.audit("hinted") || direct.out != warm.out ||
        hints.out != warm.out)
        return false;
    return pair(
               "warm-mapping", bytes, [&] { return direct.run(); }, [&] { return warm.run(); }) &&
           pair("warm-prefetch", bytes, [&] { return warm.run(); }, [&] { return hints.run(); });
}
[[=madi::bench::Benchmark{"loading", "resolve"}]] void resolve(fixture &f) {
    auto r = f.fs->resolve(asset_set<"SUB/A.BIN", "B;1">);
    madi::bench::do_not_optimize!(r);
}
[[=madi::bench::Benchmark{"loading", "fingerprint"}]] void sample(fixture &f) {
    auto r = fingerprint(*f.d, *f.fs);
    madi::bench::do_not_optimize!(r);
}
int loading(int argc, char **argv) {
    if (argc != 3)
        return 2;
    std::println(
        "case,bytes,base,subject,p95a,p95b,maxa,maxb,low,high,alloca,allocb,requestedA,requestedB,cyclesA,cyclesB,switchA,switchB");
    for (unsigned n : {64, 1024, 16384, 65536, 262144})
        if (!directory(n))
            return 1;
    for (unsigned n : {8, 32, 150, 256, 1024})
        for (unsigned mode : {0, 1, 2})
            for (bool shuffle : {false, true})
                if (!batches(n, mode, shuffle))
                    return 1;
    if (!files(argv[2]))
        return 1;
    auto b = fixtures::tables();
    auto d = disc::from(source(b));
    auto fs = iso9660::mount(*d);
    data scratch(scratch_size);
    auto field = bytes(b).subspan(16 * 2048 + 80, 8);
    struct [[=on_disc{8}]] location {
        [[=dual_endian{}]] unsigned blocks;
    };
    std::string key = "SAMPLE_TEXTURE.BIN";
    return !(pair(
                 "reflected", 8, [&] { return *cursor(field).dual<unsigned>(); },
                 [&] { return cursor(field).record<location>()->blocks; }) &&
             pair(
                 "key-hash", key.size(),
                 [&] {
                     auto h = detail::path_key(key);
                     madi::bench::do_not_optimize!(h);
                     return true;
                 },
                 [&] {
                     auto h = hoshino::kernels::xx64(key.data(), key.size());
                     madi::bench::do_not_optimize!(h);
                     return true;
                 }) &&
             pair(
                 "metadata", b.size(),
                 [&] {
                     auto h = xxh128(d->logical(), scratch);
                     madi::bench::do_not_optimize!(h);
                     return bool(h);
                 },
                 [&] {
                     auto h = fingerprint(*d, *fs);
                     madi::bench::do_not_optimize!(h);
                     return bool(h);
                 }) &&
             pair(
                 "tables", b.size(), [&] { return bool(iso9660::mount(*d)); },
                 [&] {
                     auto m = iso9660::mount(*d);
                     return m && verify_path_tables(*m) == 4u;
                 }));
}
// Input is a synthetic 1 MiB VAG with zero flags throughout.
int scaling(int argc, char **argv) {
    if (argc != 3)
        return 2;
    auto file = open_file(argv[2]);
    if (!file)
        return 1;
    auto clip = vag::open(*file);
    if (!clip || clip->frame_count() != 65536)
        return 1;
    data scratch(scratch_size);
    auto per_frame = [&] {
        for (unsigned i = 0; i < clip->frame_count(); ++i)
            if (clip->flags(i).value_or(255))
                return false;
        return true;
    };
    auto streamed = [&] {
        auto loop = clip->markers(scratch);
        return loop && !*loop;
    };
    std::println("case,amount,base,subject,p95a,p95b,maxa,maxb,low,high,alloca,allocb,"
                 "requestedA,requestedB,cyclesA,cyclesB,switchA,switchB");
    if (!per_frame() || !pair("vag-file", 1 << 20, per_frame, streamed))
        return 1;
    constexpr unsigned n = 20000;
    auto populate = [](archive_lookup policy) -> result<archive> {
        auto a = archive::create({}, n, {}, policy);
        for (unsigned i = 0; a && i < n; ++i)
            a->insert(i, {i, {}, 0})??;
        return a;
    };
    auto linear = populate(archive_lookup::linear), hashed = populate(archive_lookup::hashed);
    if (!linear || !hashed)
        return 1;
    auto scan = [] {
        std::vector<archive_entry> entries;
        for (unsigned i = 0; i < n; ++i) {
            for (auto &e : entries)
                if (e.key == i)
                    return false;
            entries.push_back({i, {}, 0});
        }
        madi::bench::do_not_optimize!(entries);
        return entries.size() == n;
    };
    return !(pair("archive-build", n, scan, [&] { return bool(populate(archive_lookup::linear)); }) &&
             pair("archive-last", n, [&] { return linear->find(n - 1)->slot; },
                  [&] { return hashed->find(n - 1)->slot; }));
}
int matrix(int argc, char **argv) {
    std::println(
        "case,bytes,base,subject,p95a,p95b,maxa,maxb,low,high,alloca,allocb,requestedA,requestedB,cyclesA,cyclesB,switchA,switchB");
    for (unsigned n : {64, 1024, 16384, 65536})
        if (!indices(n))
            return 1;
    if (!readers() || !containers())
        return 1;
    if (argc == 3 && !file_io(argv[2]))
        return 1;
    return argc > 3 ? 2 : 0;
}
}
consteval {
    madi::bench::build_runner({.commands = {{"--scaling", ^^bench::scaling}, {"--matrix", ^^bench::matrix},
                                         {"--loading", ^^bench::loading}}});
}
