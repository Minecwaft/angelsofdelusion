export module norma_tests.integration;
import std;
import norma;
import norma_fixtures;
import madi;
import madi.bench;
import hoshino;

export namespace norma_tests::integration {
using namespace norma;

norma::result<norma::source> first_image(const norma::path &image, std::string_view asset) {
    auto disc = norma::disc::open(image)??;
    auto fs = norma::iso9660::mount(disc)??;
    auto id = fs.find(asset)??;
    auto file = fs.open(id)??;
    auto texture = norma::tim2::open(file)??;
    auto picture = texture.picture(0)??;
    return picture.image_payload();
}

struct large final : detail::backend {
    result<void> read(offset at, buffer b, reader_stats *) const noexcept override {
        for (auto &v : b)
            v = std::byte((at++) >> 32);
        return {};
    }
};
[[=madi::Suite{"source", "64 bit offsets and split arithmetic"}]] void large_offsets() {
    source s(std::make_shared<large>(), (1ull << 32) + 128);
    auto sub = s.subrange({(1ull << 32) - 1, 2});
    madi::REQUIRE!(sub);
    auto b = sub->load<2>();
    madi::EXPECT!(b && (*b)[0]==std::byte{} && (*b)[1]==std::byte{1} && !s.subrange({~0ull,1}));
}

[[=madi::Suite{"integration", "cooked and both raw encodings have identical logical hashes"}]] void parity() {
    auto cooked = fixtures::iso();
    std::array<std::byte, 3577> scratch;
    auto reference = xxh128(source(cooked), scratch);
    madi::REQUIRE!(reference);
    for (unsigned mode : {1, 2}) {
        auto raw = fixtures::raw(cooked, mode);
        auto d = disc::from(source(raw), mode == 1 ? layout::mode1 : layout::mode2);
        madi::REQUIRE!(d);
        auto fs = iso9660::mount(*d);
        madi::EXPECT!(fs && fs->find("SUB/A.BIN") && verify_xxh128(d->logical(),*reference,scratch));
        madi::EXPECT!(!verify_xxh128(d->physical(),*reference,scratch));
        if (mode == 2) {
            raw[18] = raw[22] = std::byte{32};
            madi::EXPECT!(!d->logical().load<1>());
        }
    }
}
[[=madi::Suite{"integration", "prepared reads and lookup allocate nothing"}]] void allocation() {
    auto cooked = fixtures::iso(), raw = fixtures::raw(cooked, 2), texture = fixtures::tim2(16),
         audio = fixtures::vag();
    auto d = disc::from(source(raw), layout::mode2);
    madi::REQUIRE!(d);
    reader_stats stats;
    auto fs = iso9660::mount(*d, {}, {}, &stats);
    auto t = tim2::open(source(texture));
    auto v = vag::open(source(audio));
    auto a = archive::create(source(cooked), 2);
    madi::REQUIRE!(a && a->insert(1,{17,{1,4},4}) && fs && t && v && stats.indexed_records==5);
    auto h = fs->find("SUB/A.BIN");
    madi::REQUIRE!(h);
    auto s = fs->open(*h);
    madi::REQUIRE!(s);
    bool ok = true;
    auto counts = madi::bench::count([&] {
        for (unsigned i = 0; i < 256; ++i) {
            auto piece = s->subrange({i, 16});
            auto pic = t->picture(1);
            auto frame = v->frame(i % 2);
            cursor c(cooked);
            ok &= byte_range{i, 16}.fits(s->length()) && piece && piece->load<16>() && pic &&
                  pic->image_payload() && frame && frame->load<16>() && c.read_le<unsigned>() &&
                  fs->find("sub/a.bin") == *h && fs->stat(*h) && a->find(17);
        }
    });
    madi::EXPECT!(ok && counts && counts->allocations==0);
}
}

export namespace norma_tests::integration {
[[=madi::Suite{"integration", "boot path and caller-supplied decode policy"}]] void examples() {
    auto b = fixtures::iso();
    auto d = disc::from(source(b));
    madi::REQUIRE!(d);
    auto fs = iso9660::mount(*d);
    auto cfg = system_cnf::parse(source(as_bytes("BOOT2=cdrom0:/SUB/A.BIN;1")));
    madi::REQUIRE!(fs && cfg);
    auto h = cfg->validate(*fs);
    madi::REQUIRE!(h);
    auto file = fs->open(*h);
    madi::REQUIRE!(file);
    auto catalog = archive::create(*file, 1);
    madi::REQUIRE!(catalog);
    auto entry = catalog->insert(0, {123, {2047, 3}, 3});
    madi::REQUIRE!(entry);
    auto payload = catalog->open_stored(*entry);
    madi::REQUIRE!(payload);
    auto copy = [](const source &in, buffer dst) -> result<decoded> {
        in.read_exact(0, dst)??;
        return decoded{dst.size(), dst.size()};
    };
    std::array<std::byte, 3> out;
    auto ok = decode_into(*payload, out, copy, 3);
    madi::EXPECT!(ok && text_view(out)=="end");
    madi::EXPECT!(!decode_into(*payload,out,copy,2) && decode_into(*payload,out,copy,2,{},true));
}
}

export namespace norma_tests::integration {
static_assert(lba_range{2, 17, 0}.logical().begin == 4113);
[[=madi::Suite{"disc", "logical addresses with track offsets and exact ends"}]] void addresses() {
    auto image = fixtures::iso();
    for (unsigned mode = 0; mode <= 2; ++mode) {
        auto bytes = mode ? fixtures::raw(image, mode) : image;
        auto d = disc::from(source(bytes), layout(mode), 1);
        madi::REQUIRE!(d);
        std::array<std::byte, 4096> out;
        auto r = to_lba({14 * 2048 + 2047, 4096});
        madi::REQUIRE!(r && d->read_lba(*r,out));
        madi::EXPECT!(!std::memcmp(out.data(),image.data()+16*2048-1,out.size()));
        madi::EXPECT!(d->open_lba({23,0,0}) && !d->open_lba({22,2048,0}) && !d->open_lba({23,0,1}));
    }
    auto huge = disc::from(source(std::make_shared<large>(), (1ull << 32) + 2048));
    auto sub = huge->open_lba({2097151, 2047, 2});
    madi::REQUIRE!(sub);
    auto b = sub->load<2>();
    madi::EXPECT!(b && (*b)[1]==std::byte{1} && !to_lba({~0ull,2}));
}
}

export namespace norma_tests::integration {
[[=madi::Suite{"batch", "ordered scatter coalescing transaction and stale plans"}]] void scatter() {
    auto cooked = fixtures::iso();
    for (unsigned mode = 0; mode <= 2; ++mode) {
        auto raw = mode ? fixtures::raw(cooked, mode) : cooked;
        auto d = disc::from(source(raw), layout(mode));
        auto fs = iso9660::mount(*d);
        auto file = *fs->find("SUB/A.BIN");
        std::array requests{read_request{file, 2048, 2, 0}, read_request{file, 2047, 3, 2},
                            read_request{file, 2050, 0, 5}};
        std::array<std::byte, 5> dst;
        auto reader = batch_reader::open();
        madi::REQUIRE!(reader);
        batch_plan previous{};
        for (auto policy : {batch_policy::request_order, batch_policy::lba_order, batch_policy::coalesced}) {
            auto plan = reader->prepare(*fs, requests, 5, policy);
            madi::REQUIRE!(plan);
            auto bad = requests;
            bad[1].destination_offset = 1;
            madi::EXPECT!(!reader->prepare(*fs,bad,5) && !reader->execute(*fs,previous,dst));
            previous = *plan;
            bool ok = false;
            auto audit = madi::bench::count([&] {
                auto stats = reader->execute(*fs, *plan, dst);
                ok = stats && stats->requested_bytes == 5 && stats->completed_requests == 3 &&
                     stats->merged_reads == unsigned(policy == batch_policy::coalesced);
            });
            madi::EXPECT!(ok && audit && !audit->allocations && text_view(dst)=="ndend");
        }
        auto other = iso9660::mount(*d);
        madi::EXPECT!(!reader->execute(*other,previous,dst) && !reader->prepare(*other,requests,5));
        auto tiny = batch_reader::open({.max_extents = 1});
        madi::EXPECT!(!tiny->prepare(*fs,requests,5));
        if (mode) {
            raw[23 * 2352 + 15] = std::byte{};
            auto result = reader->execute(*fs, previous, dst);
            madi::EXPECT!(!result && result.error().request==0 && result.error().completed_bytes==1 &&
                          result.error().completed_requests==1);
        }
    }
}
}

export namespace norma_tests::integration {
[[=madi::Suite{"batch", "prepared indexes and optional hints never require a mapped file"}]] void budgets() {
    auto b = fixtures::iso();
    auto d = disc::from(source(b));
    for (auto policy : {lookup_policy::linear, lookup_policy::hashed}) {
        auto fs = iso9660::mount_indexed(*d, {policy});
        madi::REQUIRE!(fs);
        auto ids = fs->resolve(asset_set<"SUB/A.BIN", "B;1">);
        madi::REQUIRE!(ids && !fs->resolve(asset_set<"SUB">));
        std::array req{read_request{(*ids)[0], 2047, 3, 0}, read_request{(*ids)[1], 0, 0, 0}};
        auto reader = batch_reader::open({.scratch_bytes = 1, .prefetch = true});
        madi::REQUIRE!(reader && !reader->prepare(*fs,req,2));
        std::array<std::byte, 3> out{};
        bool ok = false;
        auto count = madi::bench::count([&] {
            auto prepared = fs->resolve(asset_set<"SUB/A.BIN", "B;1">);
            auto plan = reader->prepare(*fs, req, 3, batch_policy::coalesced);
            if (!plan || !prepared)
                return;
            auto stats = reader->execute(*fs, *plan, out);
            ok = stats && stats->source_reads == 3 && !stats->prefetch_bytes && stats->completed_requests == 2;
        });
        madi::EXPECT!(ok && count && !count->allocations && text_view(out)=="end");
    }
}
[[=madi::Suite{"batch", "grouped failure identifies the interrupted request"}]] void interrupted() {
    auto raw = fixtures::raw(fixtures::iso(), 2);
    auto d = disc::from(source(raw), layout::mode2);
    auto fs = iso9660::mount(*d);
    auto h = *fs->find("SUB/A.BIN");
    std::array requests{read_request{h, 2048, 2, 0}, read_request{h, 2047, 1, 2}};
    auto reader = batch_reader::open({.merge_gap_bytes = 2048, .gather_sectors = 4, .prefetch = true});
    auto plan = reader->prepare(*fs, requests, 3, batch_policy::coalesced);
    madi::REQUIRE!(plan);
    std::array<std::byte, 3> out;
    raw[22 * 2352 + 15] = std::byte{};
    auto ok = reader->execute(*fs, *plan, out);
    madi::EXPECT!(ok && text_view(out)=="nde");
    raw[23 * 2352 + 15] = std::byte{};
    auto error = reader->execute(*fs, *plan, out);
    madi::EXPECT!(!error && error.error().request==0 && error.error().completed_requests==1 &&
        error.error().logical_position==23*2048 && error.error().cause.at==23*2352);
}
}
