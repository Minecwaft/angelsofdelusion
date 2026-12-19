module;
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define VK_USE_PLATFORM_WIN32_KHR
#include <volk.h>
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#include <vma/vk_mem_alloc.h>
module aria;
import std;
import hoshino;
import :vk_common;

namespace aria {
surface::surface(std::unique_ptr<state> p) noexcept : s(std::move(p)) {}
surface::surface(surface &&) noexcept = default;
surface &surface::operator=(surface &&) noexcept = default;
surface::~surface() {
    if (!s || !s->gpu)
        return;
    auto &g = *s->gpu;
    // Every frame and present that touched these swapchains finishes before they go.
    (void)vk::checked::vkDeviceWaitIdle(g.handle);
    s->unregister(s->current);
    s->release_chain(s->current);
    for (auto &c : s->retired)
        if (c.swapchain)
            s->release_chain(c);
    for (auto semaphore : s->acquired)
        if (semaphore)
            vkDestroySemaphore(g.handle, semaphore, nullptr);
    if (s->surface)
        vkDestroySurfaceKHR(g.instance, s->surface, nullptr);
    --g.surfaces;
}

result<surface> surface::create(device &gpu, hoshino::surface_handles window,
                                const surface_config &config) noexcept {
    auto &g = *gpu.s;
    g.check_fault()??;
    if (!g.presentation)
        return fail(error::argument, 0, "surface: open the device with device_config::presentation");
    if (!config.latency)
        return fail(error::argument, 0, "surface_config::latency");
    std::unique_ptr<state> s(new (std::nothrow) state);
    if (!s)
        return fail(error::memory, 0, "surface state");
    VkWin32SurfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    info.hinstance = reinterpret_cast<HINSTANCE>(window.instance);
    info.hwnd = reinterpret_cast<HWND>(window.window);
    vk::checked::vkCreateWin32SurfaceKHR(g.instance, &info, nullptr, &s->surface)
        ?? vk::as(error::device, "vkCreateWin32SurfaceKHR");
    s->gpu = &g;
    ++g.surfaces; // from here the destructor cleans up
    surface out(std::move(s));
    auto &st = *out.s;
    VkBool32 supported = VK_FALSE;
    vk::checked::vkGetPhysicalDeviceSurfaceSupportKHR(g.physical, g.family, st.surface, &supported)
        ?? vk::as(error::device, "vkGetPhysicalDeviceSurfaceSupportKHR");
    if (!supported)
        return fail(error::contract, 0, "the graphics queue cannot present to this window");
    std::array<VkSurfaceFormatKHR, 64> formats{};
    std::uint32_t n = formats.size();
    vk::checked::vkGetPhysicalDeviceSurfaceFormatsKHR(g.physical, st.surface, &n, formats.data())
        ?? vk::as(error::device, "vkGetPhysicalDeviceSurfaceFormatsKHR");
    const auto list = std::span{formats}.first(n);
    const VkFormat order[]{config.srgb ? VK_FORMAT_B8G8R8A8_SRGB : VK_FORMAT_B8G8R8A8_UNORM,
                           config.srgb ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_B8G8R8A8_SRGB};
    auto found = list.end();
    for (auto f : order)
        if (found == list.end())
            found = std::ranges::find_if(list, [&](const auto &x) {
                return x.format == f && x.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
            });
    if (found == list.end())
        return fail(error::contract, 0, "the surface offers no bgra8 format");
    st.surface_format = *found;
    st.config = config;
    st.wanted = st.supports(vk::to_vk(config.mode)) ? config.mode : present_mode::fifo;
    st.recycles = g.info.caps.swapchain_maintenance1;
    st.paced = g.info.caps.present_wait && config.present_timeout_ns != 0;
    for (unsigned i = 0; i < g.frame_count; ++i) {
        VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        vk::checked::vkCreateSemaphore(g.handle, &semaphore, nullptr, &st.acquired[i])
            ?? vk::as(error::device, "acquire semaphore");
    }
    (void)(st.rebuild()??); // a minimized window gets its swapchain at the first acquire with area
    return out;
}

result<image_handle> surface::acquire(recorder &r) noexcept {
    auto &g = *s->gpu;
    g.check_fault()??;
    if (r.s != &g)
        return fail(error::argument, 0, "acquire: recorder of another device");
    auto failed = [&](failure e) noexcept -> result<image_handle> {
        if (e.code != error::lost)
            return std::unexpected(e);
        r.s = nullptr; // never submit a dropped recorder after device loss
        return g.poison(e);
    };
    if (r.acquired == s.get())
        return g.images.at_slot(s->current.slots[s->index]);
    if (r.acquired)
        return fail(error::argument, 0, "acquire: the recorder already renders another surface");
    if (s->recycles)
        s->collect();
    // Pace: let the present `latency` frames back reach the screen first. A stale swapchain is
    // rebuilt below instead; waiting on it could only time out.
    if (
        g.armed(fault_site::wait) ||
        (s->paced && !s->stale && s->current.swapchain && s->present_id >= s->first_id + s->config.latency - 1)) {
        auto waited = g.timed(g.costs.pace, [&] { return g.checked_call(fault_site::wait, VK_ERROR_DEVICE_LOST, [&] {
            const auto target = s->present_id + 1 - s->config.latency;
            return vk::checked::vkWaitForPresentKHR(g.handle, s->current.swapchain, target, s->config.present_timeout_ns);
        }); });
        if (!waited) {
            if (waited.error().value() == VK_ERROR_OUT_OF_DATE_KHR)
                s->stale = true;
            else
                return failed(vk::as(error::device, "vkWaitForPresentKHR")(waited.error()));
        }
    }
    if (s->wanted != s->mode && !s->switchable(s->wanted))
        s->stale = true;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (s->stale) {
            auto rebuilt = g.timed(g.costs.rebuild, [&] { return s->rebuild(); });
            if (!rebuilt)
                return failed(rebuilt.error());
            if (!*rebuilt)
                return image_handle{}; // no area: render nothing this frame
        }
        const auto semaphore = s->acquired[r.frame];
        std::uint32_t index = 0;
        auto got = g.timed(g.costs.acquire, [&] { return g.checked_call(fault_site::acquire, VK_ERROR_DEVICE_LOST, [&] {
            return vk::checked::vkAcquireNextImageKHR(g.handle, s->current.swapchain, 1'000'000'000ull, semaphore,
                                                       VK_NULL_HANDLE, &index);
        }); });
        if (!got) {
            if (got.error().value() == VK_ERROR_OUT_OF_DATE_KHR) {
                s->stale = true;
                ++s->out_of_date;
                g.trace.on_trace({trace_kind::out_of_date, 0});
                continue;
            }
            return failed(vk::as(error::device, "vkAcquireNextImageKHR")(got.error()));
        }
        if (*got == VK_TIMEOUT || *got == VK_NOT_READY)
            return fail(error::timeout, *got, "vkAcquireNextImageKHR");
        if (*got == VK_SUBOPTIMAL_KHR) {
            s->stale = true; // still presentable; rebuilt next frame
            ++s->suboptimal;
        }
        s->index = index;
        auto &m = g.images[s->current.slots[index]];
        m.defined = false;
        m.layout = VK_IMAGE_LAYOUT_UNDEFINED; // the previous contents are not kept
        r.acquired = s.get();
        return g.images.at_slot(s->current.slots[index]);
    }
    return image_handle{};
}

result<ticket> surface::state::present(recorder &r) noexcept {
    auto &g = *gpu;
    const auto i = index;
    if (recycles && current.fenced[i]) {
        // Wait for the prior present fence before reusing rendered[i]. Fault the owner if the wait fails.
        vk::checked::vkWaitForFences(g.handle, 1, &current.fences[i], VK_TRUE, ~0ull)
            ?? vk::as(error::device, "vkWaitForFences");
        vk::checked::vkResetFences(g.handle, 1, &current.fences[i])
            ?? vk::as(error::device, "vkResetFences");
        current.fenced[i] = false;
    }
    r.acquired = nullptr;
    auto &m = g.images[current.slots[i]];
    transition(static_cast<VkCommandBuffer>(r.commands), m, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    const auto rendered = current.rendered[i];
    const auto t = g.submit_frame(r, acquired[r.frame], rendered)??;
    current.last_ticket = t;

    VkPresentInfoKHR info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    info.waitSemaphoreCount = 1;
    info.pWaitSemaphores = &rendered;
    info.swapchainCount = 1;
    info.pSwapchains = &current.swapchain;
    info.pImageIndices = &i;
    const void **tail = &info.pNext;
    auto chain = [&](auto &next) {
        *tail = &next;
        tail = const_cast<const void **>(&next.pNext);
    };
    const std::uint64_t id = present_id + 1;
    VkPresentIdKHR ids{VK_STRUCTURE_TYPE_PRESENT_ID_KHR};
    ids.swapchainCount = 1;
    ids.pPresentIds = &id;
    if (paced)
        chain(ids);
    VkSwapchainPresentFenceInfoKHR fence{VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR};
    VkSwapchainPresentModeInfoKHR mode_info{VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_MODE_INFO_KHR};
    const VkPresentModeKHR present_with = vk::to_vk(switchable(wanted) ? wanted : mode);
    if (recycles) {
        fence.swapchainCount = 1;
        fence.pFences = &current.fences[i];
        chain(fence);
        mode_info.swapchainCount = 1;
        mode_info.pPresentModes = &present_with;
        chain(mode_info);
    }
    using outcome = decltype(vk::checked::vkQueuePresentKHR(g.queue, &info));
    auto present = [&]() noexcept -> outcome {
        if (g.inject(fault_site::present_lost))
            return std::unexpected(std::error_code(VK_ERROR_DEVICE_LOST, hoshino::win32::status_category()));
        if (g.inject(fault_site::present_stale))
            return std::unexpected(std::error_code(VK_ERROR_OUT_OF_DATE_KHR, hoshino::win32::status_category()));
        return vk::checked::vkQueuePresentKHR(g.queue, &info);
    };
    auto presented = g.timed(g.costs.present, present);
    ++presents;
    if (presented) {
        // Accepted (SUCCESS or SUBOPTIMAL): the fence will signal and the id can be waited on.
        // OUT_OF_DATE guarantees neither, so collect() relies on last_ticket for that frame.
        present_id = id;
        if (recycles) {
            current.fenced[i] = true;
            mode = present_with == vk::to_vk(wanted) ? wanted : mode;
        }
    }
    if (!presented) {
        if (presented.error().value() != VK_ERROR_OUT_OF_DATE_KHR)
            return std::unexpected(vk::as(error::device, "vkQueuePresentKHR")(presented.error()));
        stale = true;
        ++out_of_date;
        gpu->trace.on_trace({trace_kind::out_of_date, 0});
    } else if (*presented == VK_SUBOPTIMAL_KHR) {
        stale = true;
        ++suboptimal;
    }
    return t;
}

result<ticket> surface::present(recorder &&r) noexcept {
    s->gpu->check_fault()??;
    if (r.s != s->gpu || !s->gpu->recording)
        return fail(error::argument, 0, "present: recorder of another device");
    if (r.target)
        return fail(error::argument, 0, "present: rendering is still open");
    if (r.acquired && r.acquired != s.get())
        return fail(error::argument, 0, "present: the recorder renders another surface");
    if (!r.acquired)
        return s->gpu->submit_frame(r); // nothing acquired (no window area): submit only
    auto result = s->present(r);
    if (!result) {
        r.s = nullptr;
        r.acquired = nullptr;
        return s->gpu->poison(result.error());
    }
    return result;
}

// An unsupported mode resolves to FIFO here, once, so acquire never chases a mode it cannot get.
bool surface::supports(present_mode m) const noexcept { return s->supports(vk::to_vk(m)); }
void surface::set_mode(present_mode m) noexcept { s->wanted = supports(m) ? m : present_mode::fifo; }
void surface::resized() noexcept { s->stale = true; }
surface_status surface::status() const noexcept {
    const auto f = s->surface_format.format == VK_FORMAT_B8G8R8A8_SRGB ? format::bgra8_srgb : format::bgra8_unorm;
    return {s->extent.width, s->extent.height, f,           s->mode,     s->current.count, s->recycles,
            s->paced,        s->rebuilds,      s->presents, s->suboptimal, s->out_of_date};
}

recorder::~recorder() {
    if (!s)
        return;
    if (target)
        end_rendering();
    auto owner = s;
    auto done = acquired ? static_cast<surface::state *>(acquired)->present(*this)
                         : owner->submit_frame(*this);
    if (!done) (void)owner->poison(done.error());
}
}
