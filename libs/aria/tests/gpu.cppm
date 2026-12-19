export module aria.test;
import std;
import hoshino;
import nangong;
import aria;
import madi;
import madi.bench;

namespace aria_tests::gpu {
using namespace aria;
alignas(4) constexpr unsigned char vertex_spirv[]{
#embed "rect.vert.spv"
};
alignas(4) constexpr unsigned char fragment_spirv[]{
#embed "rect.frag.spv"
};
alignas(4) constexpr unsigned char quad_vertex_spirv[]{
#embed "quad.vert.spv"
};
alignas(4) constexpr unsigned char quad_fragment_spirv[]{
#embed "quad.frag.spv"
};
alignas(4) constexpr unsigned char depth_vertex_spirv[]{
#embed "depth.vert.spv"
};
template <std::size_t N> std::array<std::uint32_t, N / 4> words(const unsigned char (&bytes)[N]) noexcept {
    std::array<std::uint32_t, N / 4> out{};
    std::memcpy(out.data(), bytes, out.size() * 4);
    return out;
}
struct constants {
    std::array<float, 4> rect, color;
    std::array<float, 2> extent;
};
static_assert(sizeof(constants) == 40);
constexpr std::uint32_t width = 64, height = 64;
constexpr std::array<std::uint32_t, 4> area{16, 8, 48, 40}; // x0, y0, x1, y1

std::vector<std::byte> expected() {
    std::vector<std::byte> out(width * height * 4);
    for (std::uint32_t y = 0; y < height; ++y)
        for (std::uint32_t x = 0; x < width; ++x) {
            const bool inside = x >= area[0] && x < area[2] && y >= area[1] && y < area[3];
            const std::array<std::uint8_t, 4> pixel = inside ? std::array<std::uint8_t, 4>{255, 0, 0, 255}
                                                             : std::array<std::uint8_t, 4>{0, 0, 255, 255};
            std::memcpy(out.data() + (y * width + x) * 4, pixel.data(), 4);
        }
    return out;
}

struct outcome {
    std::vector<std::byte> pixels;
    std::uint64_t recording_allocations{};
    bool tracked{};
};
result<outcome> render(device &gpu) {
    const auto vertex = words(vertex_spirv);
    const auto fragment = words(fragment_spirv);
    const auto target = gpu.create(image_desc{width, height, format::rgba8_unorm,
                                              image_usage::color_target | image_usage::copy_source})??;
    const auto readback =
        gpu.create(buffer_desc{width * height * 4, buffer_usage::copy_dest, memory_use::readback})??;
    const auto pipeline = gpu.create(pipeline_desc{vertex, fragment, format::rgba8_unorm})??;
    const constants push{{float(area[0]), float(area[1]), float(area[2]), float(area[3])},
                         {1, 0, 0, 1},
                         {float(width), float(height)}};
    auto commands = gpu.record()??;
    result<void> recorded{};
    auto audit = madi::bench::count([&] {
        recorded = [&]() -> result<void> {
            commands.begin_rendering(target, {0, 0, 1, 1})??;
            commands.bind(pipeline)??;
            commands.push(push);
            commands.draw(6);
            commands.end_rendering();
            commands.copy(target, readback)??;
            return {};
        }();
    });
    recorded??;
    const auto done = gpu.submit(std::move(commands))??;
    gpu.wait(done)??;
    const auto bytes = gpu.map(readback)??;
    outcome out{{bytes.begin(), bytes.begin() + width * height * 4}, audit ? audit->allocations : ~0ull,
                audit && audit->allocations_tracked};
    gpu.destroy(pipeline);
    gpu.destroy(readback);
    gpu.destroy(target);
    return out;
}
struct quad_constants {
    std::uint64_t vertices;
    std::array<float, 2> extent;
    std::uint32_t texture, sampler;
};
static_assert(sizeof(quad_constants) == 24);
// A 2 x 2 texture stretched over the target with nearest filtering: each texel covers one 32 x 32
// quadrant. Pixel centers sit 1/128 from any texel edge in uv, so every vendor samples the same texel.
constexpr std::array<std::array<std::uint8_t, 4>, 4> texels{
    {{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 255, 255}}};
std::vector<std::byte> quadrants() {
    std::vector<std::byte> out(width * height * 4);
    for (std::uint32_t y = 0; y < height; ++y)
        for (std::uint32_t x = 0; x < width; ++x)
            std::memcpy(out.data() + (y * width + x) * 4, texels[(y >= 32) * 2 + (x >= 32)].data(), 4);
    return out;
}
struct textured_outcome {
    std::vector<std::byte> pixels;
    std::uint64_t recording_allocations{};
    bool tracked{}, host_copy{};
};
result<textured_outcome> render_textured(device &gpu) {
    const auto vertex = words(quad_vertex_spirv);
    const auto fragment = words(quad_fragment_spirv);
    const auto texture =
        gpu.create(image_desc{2, 2, format::rgba8_unorm, image_usage::sampled | image_usage::copy_dest})??;
    auto alternate = texels;
    std::ranges::reverse(alternate);
    const auto uploaded = gpu.upload(texture, std::as_bytes(std::span{alternate}))??;
    const auto sampler = gpu.create(sampler_desc{filter::nearest, filter::nearest, address::clamp})??;
    const auto target = gpu.create(image_desc{width, height, format::rgba8_unorm,
                                              image_usage::color_target | image_usage::copy_source})??;
    const auto readback =
        gpu.create(buffer_desc{width * height * 4, buffer_usage::copy_dest, memory_use::readback})??;
    const auto pipeline = gpu.create(pipeline_desc{vertex, fragment, format::rgba8_unorm})??;
    const std::array<std::array<float, 4>, 6> corners{{{0, 0, 0, 0},
                                                       {64, 0, 1, 0},
                                                       {0, 64, 0, 1},
                                                       {64, 0, 1, 0},
                                                       {64, 64, 1, 1},
                                                       {0, 64, 0, 1}}};
    quad_constants push{0, {float(width), float(height)}, gpu.index(texture)??, gpu.index(sampler)??};
    // Reuse a sampled texture without an intervening client wait. Alternate the
    // contents so the final pixel comparison also detects a missed replacement.
    for (unsigned i = 0; i < 3; ++i) {
        auto prior = gpu.record()??;
        push.vertices = (prior.upload(std::as_bytes(std::span{corners}))??).address;
        prior.begin_rendering(target, {0, 0, 0, 1})??;
        prior.bind(pipeline)??;
        prior.push(push);
        prior.draw(6);
        prior.end_rendering();
        gpu.submit(std::move(prior))??;
        gpu.upload(texture, std::as_bytes(std::span{i & 1 ? alternate : texels}))??;
    }
    auto commands = gpu.record()??;
    result<void> recorded{};
    auto audit = madi::bench::count([&] {
        recorded = [&]() -> result<void> {
            push.vertices = (commands.upload(std::as_bytes(std::span{corners}))??).address;
            commands.begin_rendering(target, {0, 0, 0, 1})??;
            commands.bind(pipeline)??;
            commands.push(push);
            commands.draw(6);
            commands.end_rendering();
            commands.copy(target, readback)??;
            return {};
        }();
    });
    recorded??;
    const auto done = gpu.submit(std::move(commands))??;
    gpu.wait(done)??;
    const auto bytes = gpu.map(readback)??;
    textured_outcome out{{bytes.begin(), bytes.begin() + width * height * 4},
                         audit ? audit->allocations : ~0ull,
                         audit && audit->allocations_tracked,
                         uploaded == 0};
    for (auto image : {texture, target})
        gpu.destroy(image);
    gpu.destroy(sampler);
    gpu.destroy(readback);
    gpu.destroy(pipeline);
    return out;
}
struct depth_constants {
    std::array<float, 4> rect, color;
    std::array<float, 2> extent;
    float depth;
};
static_assert(sizeof(depth_constants) == 44);
// Two overlapping squares: red near, then green far drawn after it. Where they overlap the depth
// test must keep red. Depths 0.25 and 0.75 are exact in D32, and the edges lie on pixel boundaries.
std::vector<std::byte> depth_expected() {
    std::vector<std::byte> out(width * height * 4);
    for (std::uint32_t y = 0; y < height; ++y)
        for (std::uint32_t x = 0; x < width; ++x) {
            const bool near = x >= 8 && x < 40 && y >= 8 && y < 40;
            const bool far = x >= 24 && x < 56 && y >= 24 && y < 56;
            const std::array<std::uint8_t, 4> pixel = near  ? std::array<std::uint8_t, 4>{255, 0, 0, 255}
                                                      : far ? std::array<std::uint8_t, 4>{0, 255, 0, 255}
                                                            : std::array<std::uint8_t, 4>{0, 0, 0, 255};
            std::memcpy(out.data() + (y * width + x) * 4, pixel.data(), 4);
        }
    return out;
}
result<std::vector<std::byte>> render_depth(device &gpu, bool reverse,unsigned samples=1) {
    const auto vertex = words(depth_vertex_spirv);
    const auto fragment = words(fragment_spirv);
    const auto target = gpu.create(image_desc{width, height, format::rgba8_unorm,
                                              image_usage::color_target | image_usage::copy_source})??;
    const auto depth = gpu.create(image_desc{width,height,format::d32_sfloat,image_usage::depth_target,1,samples})??;
    image_handle attachment=target;
    if(samples>1) attachment=gpu.create(image_desc{width,height,format::rgba8_unorm,image_usage::color_target,1,samples})??;
    const auto readback =
        gpu.create(buffer_desc{width * height * 4, buffer_usage::copy_dest, memory_use::readback})??;
    const auto pipeline=gpu.create(pipeline_desc{vertex,fragment,format::rgba8_unorm,format::d32_sfloat,
        false,topology::triangle_list,samples,samples==4 && gpu.info().caps.sample_shading})??;
    const float near = reverse ? 0.75f : 0.25f, far = reverse ? 0.25f : 0.75f;
    auto commands = gpu.record()??;
    commands.begin_rendering(attachment, {0, 0, 0, 1}, depth, reverse ? 0.f : 1.f)??;
    commands.bind(pipeline)??;
    commands.set_depth(true, true, reverse ? compare::greater_or_equal : compare::less_or_equal);
    commands.push(depth_constants{{8, 8, 40, 40}, {1, 0, 0, 1}, {float(width), float(height)}, near});
    commands.draw(6);
    commands.end_rendering();
    commands.begin_rendering(attachment,std::nullopt,depth,std::nullopt,samples>1?target:image_handle{})??;
    commands.bind(pipeline)??;
    commands.set_depth(true,true,reverse ? compare::greater_or_equal : compare::less_or_equal);
    commands.push(depth_constants{{24, 24, 56, 56}, {0, 1, 0, 1}, {float(width), float(height)}, far});
    commands.draw(6);
    commands.end_rendering();
    commands.copy(target, readback)??;
    gpu.wait(gpu.submit(std::move(commands))??)??;
    const auto bytes = gpu.map(readback)??;
    std::vector<std::byte> out{bytes.begin(), bytes.begin() + width * height * 4};
    gpu.destroy(target);
    if(samples>1) gpu.destroy(attachment);
    gpu.destroy(depth);
    gpu.destroy(readback);
    gpu.destroy(pipeline);
    return out;
}

result<device> opened(const device_config &config) {
    auto gpu = device::open(config);
    if (!gpu)
        std::println("device::open failed: {} (VkResult {})", gpu.error().where, gpu.error().native);
    return gpu;
}
}

export namespace aria_tests::gpu {
[[=madi::Suite{"gpu","indexed subranges preserve color and validate raster state"}, =madi::tag{"gpu"}]]
void indexed() {
    auto opened_gpu = opened({.validation=true});
    madi::REQUIRE!(opened_gpu);
    auto &gpu=*opened_gpu;
    auto vs=words(vertex_spirv);
    auto fs=words(fragment_spirv);
    auto target=gpu.create(image_desc{width,height,format::rgba8_unorm,image_usage::color_target|image_usage::copy_source});
    auto rb=gpu.create(buffer_desc{width*height*4,buffer_usage::copy_dest,memory_use::readback});
    auto pipe=gpu.create(pipeline_desc{vs,fs});
    auto ib=gpu.create(buffer_desc{32,buffer_usage::index|buffer_usage::copy_dest});
    madi::REQUIRE!(target&&rb&&pipe&&ib);
    for (auto type : {index_type::u16,index_type::u32}) {
        std::array<std::uint16_t,7> a{99,1,2,3,4,5,6};
        std::array<std::uint32_t,7> b{99,1,2,3,4,5,6};
        auto bytes=type==index_type::u16 ? std::as_bytes(std::span(a).subspan(0)) : std::as_bytes(std::span(b).subspan(0));
        madi::EXPECT!(!gpu.upload(*ib,bytes,~0ull)&&!gpu.upload(*ib,{}));
        madi::REQUIRE!(gpu.upload(*ib,bytes,4));
        auto cmd=gpu.record();
        madi::REQUIRE!(cmd);
        if(type==index_type::u16)
            madi::EXPECT!(!cmd->begin_rendering(*target,std::nullopt));
        madi::REQUIRE!(cmd->begin_rendering(*target,{0,0,1,1}));
        cmd->end_rendering();
        madi::REQUIRE!(cmd->begin_rendering(*target,std::nullopt)&&cmd->bind(*pipe));
        madi::EXPECT!(!cmd->can_draw_indexed(1)&&!cmd->bind_index(*rb,type)&&!cmd->bind_index(*ib,type,1));
        madi::EXPECT!(!cmd->set_scissor(-1,0,32,32)&&!cmd->set_topology(topology::line_list));
        madi::REQUIRE!(cmd->bind_index(*ib,type,4)&&cmd->set_scissor(16,8,32,32));
        madi::REQUIRE!(cmd->set_topology(topology::triangle_list)&&cmd->set_cull(cull_mode::back,front_face::clockwise));
        cmd->push(constants{{0,0,64,64},{1,0,0,1},{64,64}});
        madi::EXPECT!(!cmd->can_draw_indexed(32)&&!cmd->can_draw_indexed(1,2,0,~0u));
        madi::REQUIRE!(cmd->can_draw_indexed(6,1,1,1));
        cmd->draw_indexed(6,1,1,-1,1);
        cmd->end_rendering();
        madi::REQUIRE!(cmd->copy(*target,*rb));
        auto ticket=gpu.submit(std::move(*cmd));
        madi::REQUIRE!(ticket&&gpu.wait(*ticket));
        auto got=gpu.map(*rb);
        madi::EXPECT!(got&&std::ranges::equal(*got,expected()));
    }
    gpu.destroy(*ib);
    madi::EXPECT!(!gpu.upload(*ib,{}));
    madi::EXPECT!(!gpu.validation().warnings&&!gpu.validation().errors);
}

[[=madi::Suite{"gpu", "enumerate reports each GPU and the capabilities Aria uses"}, =madi::tag{"gpu"}]]
void devices() {
    std::array<device_info, 8> list{};
    auto n = device::enumerate(list);
    madi::REQUIRE!(n && *n > 0);
    for (const auto &d : std::span{list}.first(*n)) {
        const auto &c = d.caps;
        std::println("{}: Vulkan {}.{} {} | VRAM {} MiB, mappable {} MiB{} | host image copy {} | "
                     "swapchain maintenance1 {} | present id/wait {}/{} | contract {}",
                     d.label(), c.api >> 22, (c.api >> 12) & 0x3ff, c.discrete ? "discrete" : "integrated",
                     c.device_local_bytes >> 20, c.mappable_vram_bytes >> 20, rebar(c) ? " (ReBAR)" : "",
                     c.host_image_copy, c.swapchain_maintenance1, c.present_id, c.present_wait,
                     meets_contract(c) ? "met" : meets_contract(c).error().where);
    }
}

[[=madi::Suite{"gpu", "every eligible GPU clears and draws exact pixels with no validation messages"}, =madi::tag{"gpu"}]]
void draw() {
    std::array<device_info, 8> list{};
    auto n = device::enumerate(list);
    madi::REQUIRE!(n.has_value());
    const auto want = expected();
    const auto digest = hoshino::state_hash128(want);
    unsigned rendered = 0;
    for (const auto &d : std::span{list}.first(*n)) {
        if (rank(d.caps) < 0)
            continue;
        auto gpu = opened({.prefer = d.label(), .validation = true});
        madi::REQUIRE!(gpu.has_value());
        auto out = render(*gpu);
        madi::REQUIRE!(out.has_value());
        const auto report = gpu->validation();
        std::println("{}: {} validation errors, {} warnings, {} loader notices{}{}", d.label(), report.errors,
                     report.warnings, report.notices, report.errors || report.warnings ? "; first: " : "",
                     report.first.data());
        madi::EXPECT!(out->pixels == want && hoshino::state_hash128(out->pixels) == digest);
        madi::EXPECT!(!report.errors && !report.warnings);
        madi::EXPECT!(out->tracked && out->recording_allocations == 0);
        ++rendered;
    }
    madi::EXPECT!(rendered > 0);
}

[[=madi::Suite{"gpu", "vertices pulled by device address sample a bindless texture exactly on every GPU"}, =madi::tag{"gpu"}]]
void textured() {
    std::array<device_info, 8> list{};
    auto n = device::enumerate(list);
    madi::REQUIRE!(n.has_value());
    const auto want = quadrants();
    unsigned rendered = 0;
    for (const auto &d : std::span{list}.first(*n)) {
        if (rank(d.caps) < 0)
            continue;
        auto gpu = opened({.prefer = d.label(), .validation = true});
        madi::REQUIRE!(gpu.has_value());
        auto out = render_textured(*gpu);
        if (!out)
            std::println("{}: failed at {} ({})", d.label(), out.error().where, out.error().native);
        madi::REQUIRE!(out.has_value());
        const auto report = gpu->validation();
        std::println("{}: texture via {}; {} validation errors, {} warnings{}{}", d.label(),
                     out->host_copy ? "host image copy" : "staging", report.errors, report.warnings,
                     report.errors || report.warnings ? "; first: " : "", report.first.data());
        madi::EXPECT!(out->pixels == want);
        madi::EXPECT!(!report.errors && !report.warnings);
        madi::EXPECT!(out->tracked && out->recording_allocations == 0);
        // After open, caps report whether host image copy is usable, not just advertised.
        madi::EXPECT!(out->host_copy == gpu->info().caps.host_image_copy);
        ++rendered;
    }
    madi::EXPECT!(rendered > 0);
}

[[=madi::Suite{"gpu", "pools are reserved at open and never grow; the ring reports when it is full"}, =madi::tag{"gpu"}]]
void reservations() {
    auto gpu = opened({.validation = true, .buffer_bytes = 1ull << 20, .upload_bytes = 0, .ring_bytes = 4096});
    madi::REQUIRE!(gpu.has_value());
    auto fits = gpu->create(buffer_desc{256u << 10, buffer_usage::storage});
    auto too_big = gpu->create(buffer_desc{2u << 20, buffer_usage::storage});
    auto unreserved = gpu->create(buffer_desc{64, buffer_usage::copy_source, memory_use::upload});
    madi::EXPECT!(fits && !too_big && too_big.error().code == error::memory);
    madi::EXPECT!(!unreserved && unreserved.error().code == error::memory);
    madi::EXPECT!(gpu->address(*fits).value_or(0) != 0);
    auto commands = gpu->record();
    madi::REQUIRE!(commands.has_value());
    auto first = commands->allocate(4000, 64);
    auto overflow = commands->allocate(200, 64);
    auto misaligned = commands->allocate(16, 48);
    madi::EXPECT!(first && first->bytes.size() == 4000 && first->address % 64 == 0);
    madi::EXPECT!(!overflow && overflow.error().code == error::capacity);
    madi::EXPECT!(!misaligned && misaligned.error().code == error::argument);
    auto done = gpu->submit(std::move(*commands));
    madi::REQUIRE!(done && gpu->wait(*done));
    madi::EXPECT!(!gpu->validation().errors && !gpu->validation().warnings);
}

[[=madi::Suite{"gpu", "buffer uploads larger than the staging buffer go in pieces"}, =madi::tag{"gpu"}]]
void chunked_upload() {
    auto gpu = opened({.validation = true, .staging_bytes = 4096});
    madi::REQUIRE!(gpu);
    std::vector<std::byte> bytes(10240 + 4);
    for (std::size_t i = 0; i < bytes.size(); ++i)
        bytes[i] = std::byte(i * 7 + i / 251);
    auto target = gpu->create(buffer_desc{bytes.size() + 12, buffer_usage::copy_dest, memory_use::readback});
    madi::REQUIRE!(target);
    auto done = gpu->upload(*target, bytes, 12);
    madi::REQUIRE!(done && gpu->wait(*done));
    auto mapped = gpu->map(*target);
    madi::REQUIRE!(mapped);
    madi::EXPECT!(std::ranges::equal(mapped->subspan(12), bytes));
    madi::EXPECT!(!gpu->validation().errors && !gpu->validation().warnings);
}

[[=madi::Suite{"gpu", "a destroyed slot is reused only after its ticket completes"}, =madi::tag{"gpu"}]]
void reclamation() {
    auto gpu = opened({.validation = true, .images = 1});
    madi::REQUIRE!(gpu.has_value());
    const image_desc small{4, 4, format::rgba8_unorm, image_usage::color_target};
    auto first = gpu->create(small);
    madi::REQUIRE!(first.has_value());
    gpu->destroy(*first);
    auto early = gpu->create(small);
    madi::EXPECT!(!early && early.error().code == error::capacity);
    madi::EXPECT!(!gpu->index(*first)); // stale at once
    auto commands = gpu->record();       // collects what retired before the completed ticket
    madi::REQUIRE!(commands.has_value());
    auto second = gpu->create(small);
    madi::EXPECT!(second && second->slot == first->slot && second->generation != first->generation);
    auto done = gpu->submit(std::move(*commands));
    madi::REQUIRE!(done && gpu->wait(*done));
}

[[=madi::Suite{"gpu", "Repeated mip uploads cover rectangular chains and respect sampler limits"}, =madi::tag{"gpu"}]]
void mip_upload() {
    auto gpu=opened({.validation=true});
    madi::REQUIRE!(gpu);
    image_desc desc{17,4,format::rgba8_unorm,image_usage::sampled|image_usage::copy_dest,5};
    auto image=gpu->create(desc);
    auto sampler=gpu->create(sampler_desc{.anisotropy=16});
    madi::REQUIRE!(image && sampler);
    std::array<std::byte,17*4*4> pixels{};
    madi::REQUIRE!(gpu->upload(*image,pixels));
    pixels.fill(std::byte{255});
    auto ticket=gpu->upload(*image,pixels);
    madi::REQUIRE!(ticket && gpu->wait(*ticket));
    auto second=gpu->create(desc);
    madi::REQUIRE!(second);
    std::array<image_upload,2> batch{{{*image,pixels},{*second,pixels}}};
    auto before=gpu->submitted();
    batch[1].pixels=batch[1].pixels.first(4);
    madi::EXPECT!(!gpu->upload(batch) && gpu->submitted()==before);
    batch[1].pixels=pixels;
    auto both=gpu->upload(batch);
    madi::REQUIRE!(both && *both==before+1 && gpu->wait(*both));
    auto power=gpu->create(image_desc{16,4,format::rgba8_unorm,desc.usage,5});
    madi::REQUIRE!(power);
    auto initial=gpu->submitted();
    auto chain=gpu->upload(*power,std::span(pixels).first(16*4*4));
    madi::REQUIRE!(chain && gpu->wait(*chain));
    madi::EXPECT!(gpu->submitted()==initial+unsigned(!gpu->info().caps.host_image_copy));
    constexpr auto odd=rgba8_mips(17,4,5),even=rgba8_mips(16,4,5);
    std::array<std::byte,odd.bytes> a{};
    std::array<std::byte,even.bytes> b{};
    std::array<image_upload,2> packed{{{*image,a,true},{*power,b,true}}};
    packed[1].pixels=std::span(b).first(b.size()-1);
    before=gpu->submitted();
    madi::EXPECT!(!gpu->upload(packed) && gpu->submitted()==before);
    packed[1].pixels=b;
    auto ready=gpu->upload(packed);
    madi::REQUIRE!(ready && gpu->wait(*ready));
    desc.mips=6;
    madi::EXPECT!(!gpu->create(desc));
    desc.mips=0;
    madi::EXPECT!(!gpu->create(desc));
    desc.mips=2;desc.usage|=image_usage::color_target;
    madi::EXPECT!(!gpu->create(desc));
    madi::EXPECT!(!gpu->validation().errors && !gpu->validation().warnings);
}

[[=madi::Suite{"gpu", "Inline resolves discard sample storage and reject mismatched targets"}, =madi::tag{"gpu"}]]
void resolve_checks() {
    auto gpu=opened({.validation=true});
    madi::REQUIRE!(gpu);
    image_desc color{8,8,format::rgba8_unorm,image_usage::color_target};
    color.samples=3;
    madi::EXPECT!(!gpu->create(color));
    if(!gpu->info().caps.supports_samples(4)) return;
    color.samples=4;
    auto ms=gpu->create(color);
    color.samples=1;
    auto target=gpu->create(color);
    color.width=4;
    auto narrow=gpu->create(color);
    auto depth=gpu->create(image_desc{8,8,format::d32_sfloat,image_usage::depth_target});
    madi::REQUIRE!(ms && target && narrow && depth);
    auto cmd=gpu->record();
    madi::REQUIRE!(cmd);
    madi::EXPECT!(!cmd->begin_rendering(*ms,{},*depth));
    madi::EXPECT!(!cmd->begin_rendering(*target,{},{},0.f,*target));
    madi::EXPECT!(!cmd->begin_rendering(*ms,{},{},0.f,*narrow));
    madi::EXPECT!(!cmd->begin_rendering(*ms,{},{},0.f,*ms));
    madi::REQUIRE!(cmd->begin_rendering(*ms,{},{},0.f,*target));
    cmd->end_rendering();
    madi::EXPECT!(!cmd->begin_rendering(*ms,std::nullopt));
    madi::REQUIRE!(cmd->begin_rendering(*target,std::nullopt));
    cmd->end_rendering();
    auto done=gpu->submit(std::move(*cmd));
    madi::REQUIRE!(done && gpu->wait(*done));
    madi::EXPECT!(!gpu->validation().errors && !gpu->validation().warnings);
}

[[=madi::Suite{"gpu", "a full-image copy defines the destination for a later load"}, =madi::tag{"gpu"}]]
void copy_defines() {
    auto gpu = opened({.validation = true});
    madi::REQUIRE!(gpu);
    const auto both = image_usage::color_target | image_usage::copy_source | image_usage::copy_dest;
    auto from = gpu->create(image_desc{8, 8, format::rgba8_unorm, both});
    auto partial = gpu->create(image_desc{8, 8, format::rgba8_unorm, both});
    auto full = gpu->create(image_desc{8, 8, format::rgba8_unorm, both});
    madi::REQUIRE!(from && partial && full);
    auto cmd = gpu->record();
    madi::REQUIRE!(cmd && cmd->begin_rendering(*from, {0, 0, 1, 1}));
    cmd->end_rendering();
    const image_copy left{0, 0, 4, 8, 0, 0}, right{4, 0, 4, 8, 4, 0};
    madi::REQUIRE!(cmd->copy(*from, *partial, std::span{&left, 1}));
    madi::EXPECT!(!cmd->begin_rendering(*partial, std::nullopt)); // half its texels are undefined
    const image_copy halves[]{left, right};
    madi::REQUIRE!(cmd->copy(*from, *full, halves));
    madi::REQUIRE!(cmd->begin_rendering(*full, std::nullopt));
    cmd->end_rendering();
    auto done = gpu->submit(std::move(*cmd));
    madi::REQUIRE!(done && gpu->wait(*done));
    madi::EXPECT!(!gpu->validation().errors && !gpu->validation().warnings);
}

[[=madi::Suite{"gpu", "operations refuse images and buffers created without the usage they need"}, =madi::tag{"gpu"}]]
void usage_checks() {
    auto gpu = opened({.validation = true});
    madi::REQUIRE!(gpu.has_value());
    const auto target = gpu->create(image_desc{4, 4, format::rgba8_unorm, image_usage::color_target});
    const auto texture = gpu->create(image_desc{4, 4, format::rgba8_unorm, image_usage::sampled}); // no copy_dest
    const auto source = gpu->create(image_desc{4, 4, format::rgba8_unorm, image_usage::copy_source});
    const auto storage = gpu->create(buffer_desc{64, buffer_usage::storage, memory_use::readback});
    madi::REQUIRE!(target && texture && source && storage);
    std::array<std::byte, 64> pixels{};
    auto upload = gpu->upload(*texture, pixels);
    madi::EXPECT!(!upload && upload.error().code == error::argument);
    auto commands = gpu->record();
    madi::REQUIRE!(commands.has_value());
    commands->end_rendering(); // nothing open: no vkCmdEndRendering
    auto copied = commands->copy(*target, *storage);  // the image lacks copy_source
    madi::EXPECT!(!copied && copied.error().code == error::argument);
    auto into = commands->copy(*source, *storage);    // the buffer lacks copy_dest
    madi::EXPECT!(!into && into.error().code == error::argument);
    auto sampled = commands->sample(*target);
    madi::EXPECT!(!sampled && sampled.error().code == error::argument);
    auto drawn = commands->begin_rendering(*texture, {});
    madi::EXPECT!(!drawn); // not a color target (and it has a view, so not stale)
    auto done = gpu->submit(std::move(*commands));
    madi::REQUIRE!(done && gpu->wait(*done));
    madi::EXPECT!(!gpu->validation().errors && !gpu->validation().warnings);
}

[[=madi::Suite{"gpu", "depth testing keeps the nearer square with standard and reverse Z on every GPU"}, =madi::tag{"gpu"}]]
void depth() {
    std::array<device_info, 8> list{};
    auto n = device::enumerate(list);
    madi::REQUIRE!(n.has_value());
    const auto want = depth_expected();
    for (const auto &d : std::span{list}.first(*n)) {
        if (rank(d.caps) < 0)
            continue;
        auto gpu = opened({.prefer = d.label(), .validation = true});
        madi::REQUIRE!(gpu.has_value());
        for(unsigned samples:{1,2,4}) for (bool reverse : {false, true}) {
            if(!gpu->info().caps.supports_samples(samples)) continue;
            auto out = render_depth(*gpu,reverse,samples);
            if (!out)
                std::println("{}: failed at {} ({})", d.label(), out.error().where, out.error().native);
            madi::REQUIRE!(out.has_value());
            madi::EXPECT!(*out == want);
        }
        const auto report = gpu->validation();
        std::println("{}: depth; {} validation errors, {} warnings{}{}", d.label(), report.errors, report.warnings,
                     report.errors || report.warnings ? "; first: " : "", report.first.data());
        madi::EXPECT!(!report.errors && !report.warnings);
    }
}

[[=madi::Suite{"gpu", "a region copy moves only its rectangle between images and rejects bad regions"}, =madi::tag{"gpu"}]]
void region_copy() {
    auto gpu = opened({.validation = true});
    madi::REQUIRE!(gpu.has_value());
    const auto from = gpu->create(image_desc{width, height, format::rgba8_unorm,
                                             image_usage::color_target | image_usage::copy_source});
    const auto to = gpu->create(image_desc{width, height, format::rgba8_unorm,
                                           image_usage::color_target | image_usage::copy_source |
                                               image_usage::copy_dest | image_usage::sampled});
    const auto readback = gpu->create(buffer_desc{width * height * 4, buffer_usage::copy_dest, memory_use::readback});
    madi::REQUIRE!(from && to && readback);
    auto commands = gpu->record();
    madi::REQUIRE!(commands.has_value());
    madi::REQUIRE!(commands->begin_rendering(*from, {1, 0, 0, 1}));
    commands->end_rendering();
    madi::REQUIRE!(commands->begin_rendering(*to, {0, 0, 1, 1}));
    commands->end_rendering();
    auto outside = commands->copy(*from, *to, image_copy{60, 0, 8, 8, 0, 0});
    auto same = commands->copy(*from, *from, image_copy{0, 0, 8, 8, 0, 0});
    madi::EXPECT!(!outside && outside.error().code == error::argument);
    madi::EXPECT!(!same && same.error().code == error::argument);
    std::array<image_copy,2> regions{{{4,4,4,6,20,30},{8,4,4,6,23,30}}};
    madi::EXPECT!(!commands->copy(*from,*to,regions));
    regions[1].to_x=24;
    madi::REQUIRE!(commands->copy(*from,*to,regions));
    madi::REQUIRE!(commands->begin_rendering(*from, std::nullopt));
    commands->end_rendering();
    madi::REQUIRE!(commands->sample(*to));
    madi::REQUIRE!(commands->copy(*to, *readback));
    auto done = gpu->submit(std::move(*commands));
    madi::REQUIRE!(done && gpu->wait(*done));
    const auto bytes = gpu->map(*readback);
    madi::REQUIRE!(bytes.has_value());
    auto pixel = [&](unsigned x, unsigned y) { return std::to_integer<unsigned>((*bytes)[(y * width + x) * 4]); };
    auto blue = [&](unsigned x, unsigned y) { return std::to_integer<unsigned>((*bytes)[(y * width + x) * 4 + 2]); };
    madi::EXPECT!(pixel(20, 30) == 255 && pixel(27, 35) == 255 && blue(27, 35) == 0);
    madi::EXPECT!(pixel(19, 30) == 0 && pixel(28, 35) == 0 && pixel(20, 36) == 0 && blue(28, 35) == 255);
    gpu->destroy(*from);
    gpu->destroy(*to);
    gpu->destroy(*readback);
    const auto report = gpu->validation();
    madi::EXPECT!(!report.errors && !report.warnings);
}

[[=madi::Suite{"gpu", "a dropped recorder is still submitted and frees the device; uploads do not shift frame slots"}, =madi::tag{"gpu"}]]
void lifecycle() {
    auto gpu = opened({.validation = true});
    madi::REQUIRE!(gpu.has_value());
    const auto target = gpu->create(image_desc{width, height, format::rgba8_unorm,
                                               image_usage::color_target | image_usage::copy_source});
    const auto texture = gpu->create(image_desc{2, 2, format::rgba8_unorm, image_usage::sampled | image_usage::copy_dest});
    const auto readback = gpu->create(buffer_desc{width * height * 4, buffer_usage::copy_dest, memory_use::readback});
    madi::REQUIRE!(target && texture && readback);
    {
        // Dropped inside rendering: the clear and the layout change must still reach the GPU.
        auto dropped = gpu->record();
        madi::REQUIRE!(dropped.has_value());
        madi::EXPECT!(dropped->frame_index() == 0);
        madi::EXPECT!(dropped->begin_rendering(*target, {0, 1, 0, 1}).has_value());
    }
    auto commands = gpu->record();
    madi::REQUIRE!(commands.has_value());
    madi::EXPECT!(commands->frame_index() == 1);
    madi::EXPECT!(commands->begin_rendering(*target, {0, 1, 0, 1}).has_value());
    auto copied = commands->copy(*target, *readback);
    auto sampled = commands->sample(*target);
    madi::EXPECT!(!copied && copied.error().code == error::argument);
    madi::EXPECT!(!sampled && sampled.error().code == error::argument);
    auto early = gpu->submit(std::move(*commands));
    madi::EXPECT!(!early && early.error().code == error::argument);
    commands->end_rendering();
    madi::EXPECT!(commands->copy(*target, *readback).has_value());
    auto done = gpu->submit(std::move(*commands));
    madi::REQUIRE!(done && gpu->wait(*done));
    const auto bytes = gpu->map(*readback);
    madi::REQUIRE!(bytes.has_value());
    const std::array<std::byte, 4> green{std::byte{0}, std::byte{255}, std::byte{0}, std::byte{255}};
    madi::EXPECT!(std::ranges::equal(bytes->first(4), green));
    const std::array<std::uint8_t, 16> pixels{};
    madi::EXPECT!(gpu->upload(*texture, std::as_bytes(std::span{pixels})).has_value());
    auto next = gpu->record();
    madi::REQUIRE!(next.has_value());
    madi::EXPECT!(next->frame_index() == 0);
    auto last = gpu->submit(std::move(*next));
    madi::REQUIRE!(last && gpu->wait(*last));
    const auto report = gpu->validation();
    if (report.errors || report.warnings)
        std::println("first: {}", report.first.data());
    madi::EXPECT!(!report.errors && !report.warnings);
}

[[=madi::Suite{"gpu", "steady-state frames allocate nothing from record to completion"}, =madi::tag{"gpu"}]]
void steady() {
    auto gpu = opened({});
    madi::REQUIRE!(gpu.has_value());
    const auto vertex = words(vertex_spirv);
    const auto fragment = words(fragment_spirv);
    const auto target = gpu->create(image_desc{256, 256, format::rgba8_unorm, image_usage::color_target});
    const auto pipeline = gpu->create(pipeline_desc{vertex, fragment, format::rgba8_unorm});
    madi::REQUIRE!(target && pipeline);
    auto frame = [&]() -> result<void> {
        auto commands = gpu->record()??;
        commands.begin_rendering(*target, {0, 0, 0, 1})??;
        commands.bind(*pipeline)??;
        for (unsigned i = 0; i < 1000; ++i) {
            commands.push(constants{{0, 0, float(i % 256), 8}, {1, 0, 0, 1}, {256, 256}});
            commands.draw(6);
        }
        commands.end_rendering();
        auto t = gpu->submit(std::move(commands))??;
        return gpu->wait(t);
    };
    for (unsigned i = 0; i < 4; ++i)
        madi::REQUIRE!(frame().has_value());
    result<void> ran{};
    auto audit = madi::bench::count([&] {
        for (unsigned i = 0; i < 16 && ran; ++i)
            ran = frame();
    });
    madi::REQUIRE!(ran.has_value() && audit.has_value() && audit->allocations_tracked);
    std::println("{}: {} allocations over 16 frames of 1,000 draws", gpu->info().label(), audit->allocations);
    madi::EXPECT!(audit->allocations == 0);
}

[[=madi::Suite{"gpu", "presentation opens on every GPU and reports the fast paths it enabled"}, =madi::tag{"gpu"}]]
void presentation() {
    std::array<device_info, 8> list{};
    auto n = device::enumerate(list);
    madi::REQUIRE!(n.has_value());
    for (const auto &d : std::span{list}.first(*n)) {
        if (rank(d.caps, true) < 0)
            continue;
        auto gpu = opened({.prefer = d.label(), .validation = true, .presentation = true});
        madi::REQUIRE!(gpu.has_value());
        const auto &c = gpu->info().caps;
        std::println("{}: swapchain maintenance1 {}, present id {}, present wait {}", d.label(),
                     c.swapchain_maintenance1, c.present_id, c.present_wait);
        madi::EXPECT!(c.swapchain);
        madi::EXPECT!(!gpu->validation().errors && !gpu->validation().warnings);
    }
}

[[=madi::Suite{"gpu", "the validation gate reports API misuse"}, =madi::tag{"gpu"}]]
void misuse() {
    struct counter {
        std::atomic<unsigned> errors{};
        std::atomic<std::uint64_t> id{};
        void on_trace(const aria::trace_event &e) noexcept {
            if (e.kind == aria::trace_kind::validation_error) {
                ++errors;
                id = e.value;
            }
        }
    } sink;
    auto gpu = opened({.validation = true, .trace = aria::trace_ref::bind(sink)});
    madi::REQUIRE!(gpu.has_value());
    auto commands = gpu->record();
    madi::REQUIRE!(commands.has_value());
    const constants push{};
    commands->push(push, 240);
    auto done = gpu->submit(std::move(*commands));
    madi::REQUIRE!(done && gpu->wait(*done));
    madi::EXPECT!(gpu->validation().errors > 0);
    madi::EXPECT!(sink.errors.load() == gpu->validation().errors && sink.id.load() != 0);
}
[[=madi::Suite{"gpu", "submission and WSI fault recovery on a hidden window"}, =madi::tag{"gpu"}]]
void recovery() {
    using enum testing::point;
    using testing::probe;
    struct diagnostics {
        std::atomic<unsigned> issues{};
        void on_trace(const trace_event &e) noexcept {
            if (e.kind == trace_kind::validation_error || e.kind == trace_kind::validation_warning)
                ++issues;
        }
    } log;
    struct discard { void receive(const nangong::report &) noexcept {} } events;
    nangong::window hidden;
    madi::REQUIRE!(hidden.open(L"Aria WSI validation",128,128,
        nangong::sink::bind(events),false));
    for (auto site : {flush, submit, present_lost, present_stale, wait, rebuild, acquire}) {
        {
            auto gpu = opened({.validation=true,.presentation=true,.trace=trace_ref::bind(log)});
            madi::REQUIRE!(gpu);
            auto view = surface::create(*gpu,hidden.surface(),{});
            madi::REQUIRE!(view);
            const bool early = site == wait || site == rebuild || site == acquire;
            failure fault{};
            {
                auto cmd = gpu->record();
                madi::REQUIRE!(cmd);
                probe::arm(*gpu,site);
                if (site == rebuild) view->resized();
                auto image = view->acquire(*cmd);
                if (early) {
                    madi::REQUIRE!(!image);
                    fault = image.error();
                } else {
                    madi::REQUIRE!(image && *image && cmd->allocate(64));
                    auto sent = view->present(std::move(*cmd));
                    if (site == present_stale) {
                        madi::REQUIRE!(sent && view->status().out_of_date==1);
                    } else {
                        madi::REQUIRE!(!sent);
                        fault = sent.error();
                    }
                }
            }
            auto seen = probe::read(*gpu);
            madi::REQUIRE!(seen.hits==1 && seen.attempts==unsigned(!early));
            auto again = gpu->record();
            if (site == present_stale) {
                madi::REQUIRE!(again);
                auto image = view->acquire(*again);
                madi::REQUIRE!(image && *image && view->present(std::move(*again)));
            } else {
                madi::REQUIRE!(fault.code==(site==flush?error::memory:error::lost));
                auto same = [&](const auto &r) {
                    return !r && r.error().code==fault.code && r.error().native==fault.native && r.error().where==fault.where;
                };
                madi::EXPECT!(same(again));
                madi::EXPECT!(same(gpu->create(image_desc{})) && same(gpu->create(buffer_desc{})));
                madi::EXPECT!(same(gpu->create(sampler_desc{})) && same(gpu->create(pipeline_desc{})));
                madi::EXPECT!(same(gpu->wait(0)) && same(gpu->completed()));
                madi::EXPECT!(same(gpu->map({})) && same(gpu->flush({})));
                madi::EXPECT!(same(surface::create(*gpu,hidden.surface(),{})));
                madi::EXPECT!(probe::read(*gpu).attempts == seen.attempts);
                madi::EXPECT!(same(gpu->upload(buffer_handle{},{})));
                madi::EXPECT!(same(gpu->upload(image_handle{},{})));
            }
        }
        madi::REQUIRE!(log.issues.load()==0);
    }
    // Exercise destructor-only consumption separately from explicit present.
    {
        auto gpu = opened({.validation=true,.trace=trace_ref::bind(log)});
        madi::REQUIRE!(gpu);
        {
            auto cmd = gpu->record();
            madi::REQUIRE!(cmd);
            probe::arm(*gpu,submit);
        }
        auto counts = probe::read(*gpu);
        madi::REQUIRE!(counts.attempts==1 && counts.hits==1 && !gpu->record());
    }
    { auto fresh = opened({.validation=true,.trace=trace_ref::bind(log)}); madi::REQUIRE!(fresh); }
    madi::EXPECT!(!log.issues.load());
}
}
