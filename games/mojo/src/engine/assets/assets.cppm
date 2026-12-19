export module mojo.assets;
import std;
import hoshino;
import norma;
export import mojo.rez;
export import mojo.formats;

export namespace mojo::assets {
inline constexpr unsigned worlds[] = {50, 100, 200, 400, 114, 214, 414, 128, 228, 428, 142, 600};
// SetupStageArray writes group 52 into every slot of its first row.
constexpr unsigned setup_group(unsigned world, unsigned stage) {
    if (world >= 12 || !stage || stage > 19)
        return 0;
    if (!world)
        return 52;
    unsigned count = world == 11 ? 18 : world == 10 ? 1 : 12;
    return stage > count ? 0 : worlds[world] + stage + 1;
}
// Padding aliases are evidence about the table, not additional selectable stages.
constexpr unsigned stage_id(unsigned world, unsigned stage) {
    return world == 0 && stage != 1 ? 0 : setup_group(world,stage);
}
struct ResourceId {
    unsigned group, child = ~0u;
    bool operator==(const ResourceId &) const = default;
};
struct ResourceHandle {
    unsigned slot, generation;
};
struct Resource {
    ResourceId id;
    rez::record header;
    size start;
    decoded lengths;
};
static_assert(sizeof(Resource) <= 64 && alignof(Resource) <= 64);
class StageArena {
    struct alignas(64) Block {
        std::byte bytes[64];
    };
    std::vector<Block> storage;
    size budget, peak{};
    std::vector<Resource> resources;
    unsigned generation = detail::generation();

  public:
    explicit StageArena(size capacity = 32ull << 20) : budget(std::min(capacity, limits{}.expansion)) {}
    StageArena(StageArena &&) = default;
    StageArena &operator=(StageArena &&) = default;
    size used_bytes() const { return storage.size() * 64; }
    size peak_bytes() const { return peak; }
    size reserved_bytes() const { return storage.capacity() * 64; }
    std::span<const Resource> entries() const { return resources; }
    result<ResourceHandle> find(ResourceId id) const {
        for (unsigned i = 0; i < resources.size(); ++i)
            if (resources[i].id == id)
                return ResourceHandle{i, generation};
        return fail(error_code::not_found, operation::lookup, id.group);
    }
    result<bytes> view(ResourceHandle h) const {
        if (h.generation != generation || h.slot >= resources.size())
            return fail(error_code::stale_handle, operation::lookup);
        auto &e = resources[h.slot];
        return std::as_bytes(std::span(storage)).subspan(e.start, e.lengths.produced);
    }
    result<bytes> read(ResourceId id, std::optional<unsigned> type = {}) const {
        auto h = find(id)??;
        if (type && resources[h.slot].header.type != *type)
            return fail(error_code::invalid_record, operation::decode);
        return view(h);
    }
    result<void> add(ResourceId id, rez::record r, bytes raw) {
        if (raw.size() != r.stored || !r.stored || r.flags > 1 || find(id))
            return fail(error_code::invalid_record, operation::archive, r.offset);
        auto n = r.stored;
        if (r.compressed())
            n = rez::logical_size(raw, r.allocation)??;
        size old = storage.size(), start = old * 64;
        if (start + n > budget || resources.size() >= limits{}.archive_records)
            return fail(error_code::capacity_exceeded, operation::decode, start, budget, n);
        if (storage.empty())
            storage.reserve((budget + 63) / 64);
        storage.resize((start + n + 63) / 64);
        peak = std::max(peak, used_bytes());
        auto dest = std::as_writable_bytes(std::span(storage)).subspan(start, n);
        decoded lengths{n, n};
        if (r.compressed()) {
            auto d = rez::expand(raw, dest, r.allocation);
            if (!d) {
                storage.resize(old);
                return std::unexpected(d.error());
            }
            lengths = *d;
        } else
            std::memcpy(dest.data(), raw.data(), n);
        resources.push_back({id, r, start, lengths});
        return {};
    }
};
struct StageId {
    unsigned world, number;
};
struct StageAssets {
    StageArena arena;
    unsigned world, environment, group;
    // The arena owns the bytes borrowed by both validated views and moves with them.
    Grid grid{};
    std::optional<Objects> objects{};
};
struct DiscAssetSource {
    iso9660 fs;
    file_id file;
    rez::directory archive;
    std::optional<batch_reader> gather;
    std::vector<std::byte> packed;
    static result<DiscAssetSource> open(const path &image, bool gather = false) {
        return mount(disc::open(image)??, gather);
    }
    static result<DiscAssetSource> open_game(const path &cue,bool gather=false) {
        return mount(disc::open(cue, {.sibling_track = true})??, gather);
    }
  private:
    static result<DiscAssetSource> mount(const disc &medium, bool gather) {
        auto fs = iso9660::mount(medium)??;
        auto file = fs.find("RESOURCE.REZ")??;
        auto dir = rez::directory::open(fs.open(file)??)??;
        std::optional<batch_reader> reader;
        if (gather) reader.emplace(batch_reader::open({.max_requests=1,.gather_sectors=8})??);
        return DiscAssetSource{std::move(fs), file, std::move(dir), std::move(reader), {}};
    }
  public:
    result<source> reviewed() const {
        auto elf = fs.open(fs.find("SLUS_207.41")??)??;
        std::vector<std::byte> scratch(scratch_size);
        if ((xxh128(elf,scratch)??)!=rez::reviewed_elf || (xxh128(archive.input,scratch)??)!=rez::reviewed_rez)
            return fail(error_code::checksum_mismatch, operation::hash);
        return elf;
    }
    result<rez::record> lookup(unsigned group) const {
        if (group < archive.first || group - archive.first >= archive.slots.size())
            return fail(error_code::not_found, operation::lookup, group);
        auto r = archive.slots[group - archive.first];
        if (!r.stored || !rez::supported(r) || !r.range().fits(archive.table))
            return fail(error_code::invalid_record, operation::archive, r.offset, 0, 0, group);
        return r;
    }
    result<bytes> read(rez::record r) {
        if (r.stored > limits{}.expansion)
            return fail(error_code::capacity_exceeded, operation::read);
        packed.resize(r.stored);
        if (gather) {
            read_request req[]{{file, r.offset, r.stored, 0}};
            auto plan = gather->prepare(fs, req, packed.size(), batch_policy::coalesced)??;
            auto done = gather->execute(fs, plan, packed);
            if (!done) return std::unexpected(done.error().cause);
        } else {
            // The mounted REZ source already resolves file extents into logical sectors.
            archive.input.read_exact(r.offset,packed)??;
        }
        return bytes(packed);
    }
    static result<void> insert(StageArena &next, ResourceId id, rez::record r, bytes raw) {
        auto result = next.add(id, r, raw);
        if (!result) {
            result.error().record = id.group;
            if (result.error().where == operation::decode)
                result.error().at += r.offset;
        }
        return result;
    }
    result<StageArena> load(std::span<const unsigned> ids, size capacity = 32ull << 20) {
        StageArena next(capacity);
        for (auto id : ids) {
            auto r = lookup(id)??;
            auto raw = read(r)??;
            if (r.type != 19) {
                insert(next, {id}, r, raw)??;
                continue;
            }
            auto records = archive.children(r, 84)??;
            unsigned index = 0;
            for (auto child : records) {
                ResourceId key{id, index++};
                if (!child.stored)
                    continue;
                if (!rez::contains(r, child) || !child.aligned() || child.type == 19)
                    return fail(error_code::invalid_extent, operation::archive, child.offset);
                insert(next, key, child, raw.subspan(child.offset - r.offset, child.stored))??;
            }
        }
        return next;
    }
    result<StageAssets> load_stage(StageId stage) {
        reviewed()??;
        return read_stage(stage, true);
    }
    // Verify the disc once per batch so independent operations still check their own input.
    result<source> visit_boards(std::span<const StageId> ids, bool title, hoshino::executor *jobs, auto &&visit) {
        auto executable=reviewed()??;
        if(!jobs) {
            for(auto stage:ids) visit(stage,read_stage(stage,false)??)??;
        } else {
            // The archive reader has one reusable sector buffer. Gather on
            // this thread, then decode independent arenas into catalog slots.
            constexpr unsigned batch=16;
            std::vector<StageAssets> inputs;
            inputs.reserve(batch);
            while(!ids.empty()) {
                auto group=ids.first(std::min<std::size_t>(batch,ids.size()));
                inputs.clear();
                for(auto id:group) inputs.push_back(read_stage(id,false)??);
                std::array<result<void>,batch> results{};
                jobs->parallel_for(unsigned(group.size()),[&](unsigned i) noexcept {
                    results[i]=visit(group[i],inputs[i]);
                });
                for(auto &status:results) status??;
                ids=ids.subspan(group.size());
            }
        }
        // Group 52 uses the full title environment, including its world materials.
        if(title) visit(StageId{0,1},read_stage({0,1},true)??)??;
        return executable;
    }
  private:
    result<StageAssets> read_stage(StageId stage, bool with_world) {
        auto [world, number] = stage;
        auto id = stage_id(world, number);
        if (!id)
            return fail(error_code::not_found, operation::lookup, number);
        unsigned groups[]{worlds[world], worlds[world] + 1, id};
        auto selection = std::span(groups).subspan(with_world ? 0 : 2);
        StageAssets next{load(selection)??, groups[0], groups[1], id};
        next.grid=Grid::parse(next.arena.read({id,7})??)??;
        for (auto &e : next.arena.entries()) {
            if (e.id.group == id && e.id.child == 7 && e.header.type != 43)
                return fail(error_code::invalid_record, operation::archive);
            if (e.id.group == id && e.id.child == 6) {
                if (e.header.type != 42)
                    return fail(error_code::invalid_record, operation::archive);
                next.objects=Objects::parse(next.arena.read(e.id)??)??;
            }
            if (e.header.type == 26)
                Texture::parse(next.arena.read(e.id)??)??;
        }
        return next;
    }
};
template <class T>
concept StageSource = requires(T &source, StageId id) {
    { source.load_stage(id) } -> std::same_as<result<StageAssets>>;
};
static_assert(StageSource<DiscAssetSource>);
}
