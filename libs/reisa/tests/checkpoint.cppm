export module reisa_tests.checkpoint;
import hoshino.settings;
import hoshino;
import std;
import madi;
import madi.bench;
import reisa;
import reisa.persistence;

export namespace reisa_tests::sectors {
struct Record { reisa::entity_uid uid,parent_uid; unsigned status,inventory; };
using Save=reisa::sector_image<Record,4,3>;
[[=madi::Suite{"checkpoint","cold payload generations, zone handoff and compact undo"}]]
void handoff() {
    reisa::cold_pool<char,1> pool;
    auto a=pool.store("quest");
    madi::REQUIRE!(a && !pool.store("second") && pool.release(*a));
    auto b=pool.store("second");
    madi::EXPECT!(b && !pool.resolve(*a) && pool.resolve(*b)->size()==7);
    auto source=Save::stage(std::array{Record{1,0,0,9},Record{2,1,0,3}},1);
    auto target=Save::stage({},2);
    std::array<reisa::entity_uid,2> ids{1,2};
    madi::REQUIRE!(source && target && !source->handoff(*target,std::span(ids).first(1)));
    madi::EXPECT!(source->rows().size()==2 && target->rows().empty());
    madi::REQUIRE!(source->handoff(*target,ids).has_value());
    madi::EXPECT!(source->rows().empty() && target->rows()[1].parent_uid==1 && target->rng()==2);
    auto log=reisa::undo_log<unsigned>::open(10000);
    madi::REQUIRE!(log.has_value());
    for(unsigned i=0;i<10000;++i) madi::REQUIRE!(log->record(i).has_value());
    madi::EXPECT!(!log->record(0));
    unsigned value=10000;
    while(log->size()) {
        auto undo=[&](unsigned before) noexcept -> reisa::result<void> {
            if(before+1!=value) return std::unexpected(reisa::error::invalid_argument);
            value=before;
            return {};
        };
        madi::REQUIRE!(log->undo(undo).has_value());
    }
    madi::EXPECT!(value==0);
}
struct [[=reisa::relation{4}]] Tree {};
struct Data { unsigned status,inventory; };
using W=reisa::world<reisa::schema<Data,Tree,reisa::capacity<4>>>;
[[=madi::Suite{"checkpoint","packed inventory status churn preserves one populated table"}]]
void statuses() {
    using Actors=reisa::world<reisa::schema<Data,reisa::capacity<64>>>;
    auto w=std::move(*Actors::open({.max_tables=2}));
    for(unsigned i=0;i<64;++i) madi::REQUIRE!(w.spawn(Data{0,i}).has_value());
    unsigned seed=17;
    auto run=[&]{
        for(unsigned t=0;t<256;++t) w.query<reisa::write<Data>>().each([&](reisa::entity,Data& d) {
            seed=seed*1664525u+1013904223u;
            d.status^=seed;
        });
    };
    auto counts=madi::bench::count(run);
    madi::EXPECT!(counts && counts->allocations_tracked && !counts->allocations && w.stats().tables==2);
    auto expected=reisa::world_hash(w);
    w.query<reisa::write<Data>>().each([](reisa::entity,Data& d){d.status=0;});
    seed=17;
    run();
    madi::EXPECT!(reisa::world_hash(w)==expected);
}

[[=madi::Suite{"checkpoint","disk publication preserves the old sector on staging failure"}]]
void disk() {
    namespace fs=std::filesystem;
    std::error_code ec;
    const fs::path dir=L"reisa-checkpoint-fixture";
    // Only touch files under a directory created by this invocation.
    madi::REQUIRE!(fs::create_directory(dir,ec));
    const auto slot=dir/L"saved.bin";
    const auto pending=dir/L"saved.bin.pending";
    std::array<std::byte,Save::max_bytes> buffer{};
    std::array rows{Record{9,0,1,3}};
    auto first=Save::stage(rows,77);
    auto second=Save::stage(rows,88);
    bool ok=first && second && first->publish(slot,buffer) && fs::create_directory(pending,ec);
    if(ok) {
        auto failure=second->publish(slot,buffer);
        auto loaded=Save::read(slot,buffer);
        ok=!failure && loaded && loaded->rng()==77 && !Save::read(slot,std::span(buffer).first(3));
    }
    fs::remove(pending,ec);
    if(ok) {
        auto published=second->publish(slot,buffer);
        auto loaded=Save::read(slot,buffer);
        ok=published && loaded && loaded->rng()==88 && loaded->rows()[0].uid==9;
    }
    fs::remove(slot,ec);
    madi::EXPECT!(fs::remove(dir,ec) && ok);
}

[[=madi::Suite{"checkpoint","reject pre-envelope sectors, write envelopes and reject short or corrupt images"}]]
void migrate() {
    auto record=hoshino::settings<Record,3>::save(Record{4,0,3,7});
    std::array<std::uint64_t,7> header{0x5245495341534533ull,3,record.size(),1,17,0,0};
    std::array<std::byte,sizeof(header)+record.size()> old{};
    std::memcpy(old.data(),header.data(),sizeof(header));
    std::memcpy(old.data()+sizeof(header),record.data(),record.size());
    const auto digest=hoshino::state_hash128(old);
    std::memcpy(old.data()+40,&digest,16);
    madi::EXPECT!(!Save::decode(old));
    std::array rows{Record{4,0,3,7}};
    auto migrated=Save::stage(rows,17);
    madi::REQUIRE!(migrated.has_value());
    std::array<std::byte,Save::max_bytes> bytes;
    auto size=migrated->encode(bytes);
    madi::REQUIRE!(size && *size==hoshino::envelope<0x43455352u,3>::size_for(24+record.size()));
    auto wire=std::span(bytes).first(*size);
    madi::EXPECT!(hoshino::envelope<0x43455352u,3>::open(wire).has_value());
    for(unsigned n=0;n<*size;++n) madi::EXPECT!(!Save::decode(wire.first(n)));
}

[[=madi::Suite{"checkpoint","sector round trip, staged links, stale handles and invalid data"}]]
void visit() {
    std::array rows{Record{4,9,3,7},Record{9,0,1,3},Record{2,4,0,3}};
    auto stage=Save::stage(rows,77);
    madi::REQUIRE!(stage && stage->rows()[0].uid==2);
    std::array<std::byte,Save::max_bytes> buffer{};
    auto wire=std::span(buffer).first(*stage->encode(buffer));
    struct Patch { unsigned status,bonus=17; reisa::entity_uid parent_uid,uid; };
    auto patch=reisa::sector_image<Patch,6,3>::decode(wire);
    madi::REQUIRE!(patch && patch->rows()[0].bonus==17 && patch->rows()[0].uid==2);
    struct Wrong { reisa::entity_uid uid,parent_uid; int status; unsigned inventory; };
    using Bad=reisa::sector_image<Wrong,4,3>;
    madi::EXPECT!(!Bad::decode(wire));
    auto image=Save::decode(wire);
    madi::REQUIRE!(image && image->rng()==77);
    auto prepare=[&](unsigned epoch,unsigned capacity) {
        return image->prepare<W>({.capacity=capacity},epoch,
            [](W& w,const Record& r){return w.spawn(Data{r.status,r.inventory});},
            [](W& w,reisa::entity e,reisa::entity p){return w.attach<Tree>(e,p);});
    };
    auto live=prepare(1,4);
    madi::REQUIRE!(live.has_value());
    auto first=live->resolve(2,1);
    madi::EXPECT!(live->world.parent<Tree>(first)==live->resolve(4,1));
    madi::EXPECT!(!prepare(2,2) && live->resolve(2,1)==first);
    madi::REQUIRE!(live->world.destroy(first).has_value());
    madi::EXPECT!(live->resolve(2,1).is_null());
    live=prepare(2,4);
    madi::REQUIRE!(live && live->resolve(2,1).is_null() && !live->resolve(2,2).is_null());
    madi::EXPECT!(!Save::decode(wire.first(wire.size()-1)));
    using Other=reisa::sector_image<Record,4,4>;
    madi::EXPECT!(!Other::decode(wire));
    for(auto& b:wire) {
        b^=std::byte{1};
        madi::EXPECT!(!Save::decode(wire));
        b^=std::byte{1};
    }
    rows[1].parent_uid=2;
    madi::EXPECT!(!Save::stage(rows,77));
    rows[1].parent_uid=8;
    madi::EXPECT!(!Save::stage(rows,77));
    rows[1].parent_uid=0;
    rows[2].uid=4;
    madi::EXPECT!(!Save::stage(rows,77));
    reisa::pool_range range{1,~0u};
    madi::EXPECT!(!range.resolve(wire));
}

struct Large { reisa::entity_uid uid,parent_uid; std::uint32_t payload[60]; };
static_assert(sizeof(Large)==256);
using Big=reisa::sector_image<Large,4096,1>;
[[=madi::Suite{"checkpoint","a sector larger than the thread stack stages, hands off and round-trips"}]]
void large() {
    std::vector<Large> rows(4096);
    for(unsigned i=0;i<rows.size();++i) {
        rows[i].uid=i+1;
        rows[i].parent_uid=i ? i : 0; // one long chain
        rows[i].payload[59]=i;
    }
    auto source=Big::stage(std::span(rows).first(4000),5);
    madi::REQUIRE!(source.has_value());
    std::vector<Large> tail(rows.begin()+3990,rows.begin()+4000);
    tail[0].parent_uid=0;
    auto zone=Big::stage(tail,7);
    madi::REQUIRE!(zone.has_value());
    std::array<reisa::entity_uid,10> moving{};
    for(unsigned i=0;i<10;++i) moving[i]=3991+i;
    auto empty=Big::stage({},8);
    madi::REQUIRE!(empty && zone->handoff(*empty,moving).has_value());
    madi::EXPECT!(zone->rows().empty() && empty->rows().size()==10 && empty->rows()[9].payload[59]==3999);
    std::vector<std::byte> buffer(Big::max_bytes);
    auto bytes=source->encode(buffer);
    madi::REQUIRE!(bytes.has_value());
    auto back=Big::decode(std::span(buffer).first(*bytes));
    madi::REQUIRE!(back && back->rows().size()==4000 && back->rng()==5);
    madi::EXPECT!(back->rows()[3999].payload[59]==3999 && back->rows()[3999].parent_uid==3999);
}

enum class Mood : std::uint8_t { calm, angry };
struct Mooded { reisa::entity_uid uid,parent_uid; Mood mood; std::uint8_t pad[7]; };
[[=madi::Suite{"checkpoint","enum fields round-trip as their underlying integer"}]]
void enums() {
    using Moods=reisa::sector_image<Mooded,2,1>;
    auto image=Moods::stage(std::array{Mooded{1,0,Mood::angry,{}}},3);
    madi::REQUIRE!(image.has_value());
    std::array<std::byte,Moods::max_bytes> buffer{};
    auto bytes=image->encode(buffer);
    madi::REQUIRE!(bytes.has_value());
    auto back=Moods::decode(std::span(buffer).first(*bytes));
    madi::EXPECT!(back && back->rows()[0].mood==Mood::angry);
}
}
