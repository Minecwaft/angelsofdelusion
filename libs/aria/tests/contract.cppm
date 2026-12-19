export module aria_tests.contract;
import std;
import aria;
import madi;

namespace aria_tests::contract {
using namespace aria;
static_assert(!std::copyable<unique_image> && std::is_nothrow_move_constructible_v<unique_image>);
static_assert(std::same_as<decltype(std::declval<device &>().make(buffer_desc{})),result<unique_buffer>>);
static_assert(spirv({3,2,35,7, 0,0,1,0, 0,0,0,0, 1,0,0,0, 0,0,0,0})[1]==0x10000);
[[=madi::Suite{"contract","packed RGBA mip chains cover rectangular textures and reject impossible dimensions"}]]
void mip_chains() {
    auto chain=rgba8_mips(7,3,3);
    madi::EXPECT!(chain.bytes==100 && chain.levels[1].offset==84 && chain.levels[2].offset==96);
    madi::EXPECT!(rgba8_mips(1,8,4).bytes==60);
    madi::EXPECT!(rgba8_mips(1,8,5).bytes==0);
    madi::EXPECT!(rgba8_mips(~0u,~0u,1).bytes==0);
}
capabilities full() noexcept {
    capabilities c{};
    c.api = api_version(1, 4);
    c.discrete = c.graphics_queue = true;
    c.dynamic_rendering = c.synchronization2 = c.timeline = c.device_address = c.descriptor_indexing = true;
    c.scalar_layout = c.maintenance5 = c.push_descriptor = c.int64 = c.host_image_copy = true;
    c.swapchain = c.swapchain_maintenance1 = c.present_id = c.present_wait = true;
    c.device_local_bytes = 6ull << 30;
    c.mappable_vram_bytes = 214ull << 20;
    c.max_push_bytes = 256;
    return c;
}
bool missing(const capabilities &c, std::string_view what, bool presentation = false) noexcept {
    auto r = meets_contract(c, presentation);
    return !r && r.error().code == error::contract && r.error().where == what;
}
}

export namespace aria_tests::contract {
[[=madi::Suite{"contract", "the Vulkan 1.4 contract names the first missing requirement"}]]
void requirements() {
    madi::EXPECT!(meets_contract(full()).has_value() && meets_contract(full(), true).has_value());
    auto c = full();
    c.api = api_version(1, 3);
    madi::EXPECT!(missing(c, "Vulkan 1.4"));
    c = full();
    c.maintenance5 = false;
    madi::EXPECT!(missing(c, "maintenance5"));
    c = full();
    c.descriptor_indexing = false;
    c.timeline = false;
    madi::EXPECT!(missing(c, "timelineSemaphore"));
    c = full();
    c.max_push_bytes = 128;
    madi::EXPECT!(missing(c, "256 push-constant bytes"));
    // Host image copy is optional; presentation features matter only when asked for.
    c = full();
    c.host_image_copy = false;
    // Presentation needs only the swapchain; maintenance1 and present wait are fast paths.
    c.present_wait = c.present_id = c.swapchain_maintenance1 = false;
    madi::EXPECT!(meets_contract(c, true).has_value());
    c.swapchain = false;
    madi::EXPECT!(meets_contract(c).has_value() && missing(c, "VK_KHR_swapchain", true));
}

[[=madi::Suite{"contract", "ranking prefers discrete GPUs, then mappable VRAM, then capacity"}]]
void ranking() {
    auto discrete = full();
    auto integrated = full();
    integrated.discrete = false;
    integrated.device_local_bytes = integrated.mappable_vram_bytes = 5ull << 30; // unified memory
    madi::EXPECT!(rank(discrete) > rank(integrated) && rank(integrated) > 0);
    auto resizable = full();
    resizable.device_local_bytes = 4ull << 30;
    resizable.mappable_vram_bytes = 4ull << 30;
    madi::EXPECT!(rebar(resizable) && !rebar(discrete) && rank(resizable) > rank(discrete));
    auto edge = full();
    edge.mappable_vram_bytes = 256ull << 20;
    madi::EXPECT!(!rebar(edge));
    ++edge.mappable_vram_bytes;
    madi::EXPECT!(rebar(edge));
    auto old = full();
    old.api = api_version(1, 3);
    madi::EXPECT!(rank(old) == -1);
    auto headless = full();
    headless.swapchain = false;
    madi::EXPECT!(rank(headless) > 0 && rank(headless, true) == -1);
}

[[=madi::Suite{"contract", "value-initialized handles are null and compare by slot and generation"}]]
void handles() {
    madi::EXPECT!(!buffer_handle{} && !image_handle{} && !pipeline_handle{});
    madi::EXPECT!(buffer_handle{0, 1} && buffer_handle{3, 2} == buffer_handle{3, 2} && !(buffer_handle{3, 2} == buffer_handle{3, 3}));
}
}
