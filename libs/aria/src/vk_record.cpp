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
[[=hoshino::hot]] result<void> recorder::begin_pass(image_handle h, std::optional<std::array<float, 4>> clear, image_handle d,
                                                        std::optional<float> depth_clear, image_handle resolve) noexcept {
    if (target)
        return fail(error::argument, 0, "begin_rendering: rendering is open");
    auto *image = s->images.get(h);
    if (!image || !image->view || image->depth)
        return fail(error::stale, 0, "begin_rendering: image");
    if (!(image->usage & image_usage::color_target))
        return fail(error::argument, 0, "begin_rendering: image needs color_target");
    auto *depth = d ? s->images.get(d) : nullptr;
    if (d && (!depth || !depth->depth))
        return fail(error::stale, 0, "begin_rendering: depth image");
    if (depth && !(depth->usage & image_usage::depth_target))
        return fail(error::argument, 0, "begin_rendering: depth image needs depth_target");
    if (depth && (depth->width!=image->width || depth->height!=image->height || depth->samples!=image->samples))
        return fail(error::argument,0,"begin_rendering: depth size or samples");
    auto *out=resolve?s->images.get(resolve):nullptr;
    if(resolve && !out) return fail(error::stale,0,"begin_rendering: resolve");
    if(out && (image->samples==1 || out->samples!=1 || !(out->usage&image_usage::color_target) ||
               out->width!=image->width || out->height!=image->height || out->pixels!=image->pixels))
        return fail(error::argument,0,"begin_rendering: incompatible resolve target");
    auto commands = static_cast<VkCommandBuffer>(this->commands);
    if ((!clear && !image->defined) || (depth && !depth_clear && !depth->defined))
        return fail(error::argument, 0, "load: undefined contents");
    if (depth && depth_clear && !(*depth_clear >= 0 && *depth_clear <= 1))
        return fail(error::argument, 0, "depth clear outside [0,1]");
    draw_state = {{}, {}, 0, image->width, image->height, image->pixels, depth != nullptr,image->samples};
    image->defined = !out;
    if (depth) depth->defined = !out;
    transition(commands, *image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,0,clear.has_value());
    VkRenderingAttachmentInfo depth_attachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    if (depth) {
        transition(commands, *depth, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,0,depth_clear.has_value());
        depth_attachment.imageView = depth->view;
        depth_attachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        depth_attachment.loadOp = depth_clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        depth_attachment.storeOp = out?VK_ATTACHMENT_STORE_OP_DONT_CARE:VK_ATTACHMENT_STORE_OP_STORE;
        depth_attachment.clearValue.depthStencil = {depth_clear.value_or(0.f), 0};
    }
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = image->view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    color.storeOp = out?VK_ATTACHMENT_STORE_OP_DONT_CARE:VK_ATTACHMENT_STORE_OP_STORE;
    if(out) {
        transition(commands,*out,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,0,true);
        color.resolveImageView=out->view;
        color.resolveImageLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.resolveMode=VK_RESOLVE_MODE_AVERAGE_BIT;
        out->defined=true;
    }
    if (clear) std::memcpy(color.clearValue.color.float32, clear->data(), 16);
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea = {{0, 0}, {image->width, image->height}};
    info.layerCount = 1;
    info.colorAttachmentCount = 1;
    info.pColorAttachments = &color;
    if (depth)
        info.pDepthAttachment = &depth_attachment;
    vkCmdBeginRendering(commands, &info);
    const VkViewport viewport{0, 0, float(image->width), float(image->height), 0, 1};
    const VkRect2D scissor{{0, 0}, {image->width, image->height}};
    vkCmdSetViewportWithCount(commands, 1u, &viewport);
    vkCmdSetScissorWithCount(commands, 1u, &scissor);
    vkCmdSetCullMode(commands, VkCullModeFlags(VK_CULL_MODE_NONE));
    vkCmdSetFrontFace(commands, VK_FRONT_FACE_COUNTER_CLOCKWISE);
    vkCmdSetPrimitiveTopology(commands, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
    vkCmdSetDepthTestEnable(commands, VkBool32(VK_FALSE));
    vkCmdSetDepthWriteEnable(commands, VkBool32(VK_FALSE));
    vkCmdSetDepthCompareOp(commands, VK_COMPARE_OP_ALWAYS);
    target = h;
    return {};
}

[[=hoshino::hot]] void recorder::end_rendering() noexcept {
    if (!target)
        return; // nothing is open
    vkCmdEndRendering(static_cast<VkCommandBuffer>(commands));
    target = {};
}

[[=hoshino::hot]] void recorder::set_depth(bool test, bool write, compare op) noexcept {
    auto commands = static_cast<VkCommandBuffer>(this->commands);
    if(std::exchange(draw_state.test,test)!=test)
        vkCmdSetDepthTestEnable(commands, VkBool32(test));
    if(std::exchange(draw_state.write,write)!=write)
        vkCmdSetDepthWriteEnable(commands, VkBool32(write));
    if(std::exchange(draw_state.comparison,op)!=op)
        vkCmdSetDepthCompareOp(commands, vk::to_vk(op));
}

[[=hoshino::hot]] result<void> recorder::bind(pipeline_handle h) noexcept {
    auto *p = s->pipelines.get(h);
    if (!p)
        return fail(error::stale, 0, "bind: pipeline");
    if (!target || p->color != draw_state.color || p->depth != draw_state.depth || p->samples!=draw_state.samples)
        return fail(error::argument, 0, "bind: attachment mismatch");
    if(std::exchange(draw_state.primitive,p->primitive)!=p->primitive)
        vkCmdSetPrimitiveTopology(static_cast<VkCommandBuffer>(commands), vk::to_vk(p->primitive));
    if(std::exchange(draw_state.pipeline,h)==h) return {};
    vkCmdBindPipeline(static_cast<VkCommandBuffer>(commands), VK_PIPELINE_BIND_POINT_GRAPHICS,
                p->pipeline);
    return {};
}

[[=hoshino::hot]] result<void> recorder::bind_index(buffer_handle h, index_type type, std::uint64_t offset) noexcept {
    if (!target || !vk::known(type)) return fail(error::argument, 0, "index binding");
    auto b = s->buffers.get(h);
    if (!b) return fail(error::stale, 0, "index buffer");
    unsigned size = type == index_type::u16 ? 2 : 4;
    if (!(b->usage & buffer_usage::index) || offset % size || offset >= b->bytes)
        return fail(error::argument, 0, "index buffer usage or offset");
    draw_state.indices = h;
    draw_state.capacity = (b->bytes - offset) / size;
    vkCmdBindIndexBuffer(static_cast<VkCommandBuffer>(commands), b->buffer, VkDeviceSize(offset),
                vk::to_vk(type));
    return {};
}
[[=hoshino::hot]] void recorder::draw_indexed(std::uint32_t indices, std::uint32_t instances,
        std::uint32_t first_index, std::int32_t vertex_offset, std::uint32_t first_instance) noexcept {
    if (indices && instances)
        vkCmdDrawIndexed(static_cast<VkCommandBuffer>(commands), indices, instances, first_index, vertex_offset, first_instance);
}
[[=hoshino::hot]] result<void> recorder::set_scissor(std::int32_t x, std::int32_t y,
        std::uint32_t w, std::uint32_t h) noexcept {
    if (!target || x < 0 || y < 0 || !w || !h || std::uint64_t(x) + w > draw_state.width ||
        std::uint64_t(y) + h > draw_state.height)
        return fail(error::argument, 0, "scissor");
    const VkRect2D rect{{x,y},{w,h}};
    vkCmdSetScissorWithCount(static_cast<VkCommandBuffer>(commands), 1u, &rect);
    return {};
}
[[=hoshino::hot]] result<void> recorder::set_cull(cull_mode mode, front_face face) noexcept {
    if (!target || !vk::known(mode) || !vk::known(face)) return fail(error::argument, 0, "culling");
    if(std::exchange(draw_state.culling,mode)!=mode)
        vkCmdSetCullMode(static_cast<VkCommandBuffer>(commands), vk::to_vk(mode));
    if(std::exchange(draw_state.winding,face)!=face)
        vkCmdSetFrontFace(static_cast<VkCommandBuffer>(commands), vk::to_vk(face));
    return {};
}
[[=hoshino::hot]] result<void> recorder::set_topology(topology t) noexcept {
    if (!target || !draw_state.pipeline || !vk::known(t))
        return fail(error::argument, 0, "topology");
    auto p = s->pipelines.get(draw_state.pipeline);
    if (!p) return fail(error::stale, 0, "topology pipeline");
    if (primitive_class(t) != primitive_class(p->primitive))
        return fail(error::argument, 0, "topology class");
    if(std::exchange(draw_state.primitive,t)!=t)
        vkCmdSetPrimitiveTopology(static_cast<VkCommandBuffer>(commands), vk::to_vk(t));
    return {};
}

[[=hoshino::hot]] void recorder::push(std::span<const std::byte> bytes, std::uint32_t offset) noexcept {
    vkCmdPushConstants(static_cast<VkCommandBuffer>(commands), s->layout,
                VkShaderStageFlags((VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT)), offset, std::uint32_t(bytes.size()),
                static_cast<const void *>(bytes.data()));
}

[[=hoshino::hot]] void recorder::draw(std::uint32_t vertices, std::uint32_t instances, std::uint32_t first) noexcept {
    vkCmdDraw(static_cast<VkCommandBuffer>(commands), vertices, instances, first, 0u);
}

[[=hoshino::hot]] result<gpu_slice> recorder::allocate(std::size_t bytes, std::size_t align) noexcept {
    if (!s->ring.data)
        return fail(error::capacity, 0, "ring disabled");
    if (!align || align > 256 || (align & (align - 1)))
        return fail(error::argument, 0, "allocate: alignment");
    const auto share = s->ring_share;
    const auto offset = (used + align - 1) & ~(align - 1);
    if (offset > share || bytes > share - offset)
        return fail(error::capacity, 0, "ring full");
    used = offset + bytes;
    const auto base = frame * share + offset;
    return gpu_slice{s->ring.address + base, {s->ring.data + base, bytes}};
}

[[=hoshino::hot]] result<gpu_slice> recorder::upload(std::span<const std::byte> bytes, std::size_t align) noexcept {
    auto slice = allocate(bytes.size(), align)??;
    std::memcpy(slice.bytes.data(), bytes.data(), bytes.size());
    return slice;
}

[[=hoshino::hot]] result<void> recorder::sample(image_handle h) noexcept {
    if (target)
        return fail(error::argument, 0, "sample: inside rendering");
    auto *image = s->images.get(h);
    if (!image)
        return fail(error::stale, 0, "sample: image");
    if (!(image->usage & image_usage::sampled))
        return fail(error::argument, 0, "sample: image needs sampled");
    transition(static_cast<VkCommandBuffer>(commands), *image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    return {};
}

[[=hoshino::hot]] result<void> recorder::copy(image_handle from, buffer_handle to) noexcept {
    auto *image = s->images.get(from);
    auto *buffer = s->buffers.get(to);
    if (target)
        return fail(error::argument, 0, "copy: inside rendering");
    if (!image || !buffer)
        return fail(error::stale, 0, "copy");
    // Swapchain images carry copy_source only when the surface supports TRANSFER_SRC.
    if (!(image->usage & image_usage::copy_source))
        return fail(error::argument, 0, "copy: image needs copy_source");
    if (!(buffer->usage & buffer_usage::copy_dest))
        return fail(error::argument, 0, "copy: buffer needs copy_dest");
    if (buffer->bytes < VkDeviceSize(image->width) * image->height * 4)
        return fail(error::argument, 0, "copy: buffer too small");
    auto commands = static_cast<VkCommandBuffer>(this->commands);
    transition(commands, *image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy region{};
    region.imageSubresource = {VkImageAspectFlags(image->depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0,
                               0, 1};
    region.imageExtent = {image->width, image->height, 1};
    vkCmdCopyImageToBuffer(commands, image->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer->buffer,
                1u, &region);
    VkMemoryBarrier2 host{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    host.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    host.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    host.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    host.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &host;
    vkCmdPipelineBarrier2(commands, &dependency);
    return {};
}

[[=hoshino::hot]] result<void> recorder::copy(image_handle from,image_handle to,std::span<const image_copy> regions) noexcept {
    std::array<VkImageCopy,16> copies;
    if(regions.empty() || regions.size()>copies.size())
        return fail(error::argument,0,"copy: expected 1..16 regions");
    auto *source = s->images.get(from);
    auto *destination = s->images.get(to);
    if (target)
        return fail(error::argument, 0, "copy: inside rendering");
    if (!source || !destination)
        return fail(error::stale, 0, "copy");
    if (source == destination || source->depth || destination->depth)
        return fail(error::argument, 0, "copy: two distinct color images");
    if (!(source->usage & image_usage::copy_source) || !(destination->usage & image_usage::copy_dest))
        return fail(error::argument, 0, "copy: images need copy_source and copy_dest");
    auto inside = [](std::uint64_t at, std::uint64_t extent, std::uint64_t limit) { return at + extent <= limit; };
    unsigned index=0;
    std::uint64_t written=0;
    for(auto region:regions) {
        if (!region.width || !region.height || !inside(region.x, region.width, source->width) ||
            !inside(region.y, region.height, source->height) || !inside(region.to_x, region.width, destination->width) ||
            !inside(region.to_y, region.height, destination->height))
            return fail(error::argument, 0, "copy: region outside an image");
        for(auto &prev:std::span(copies).first(index)) {
            unsigned x=unsigned(prev.dstOffset.x),y=unsigned(prev.dstOffset.y);
            if(region.to_x<x+prev.extent.width && x<region.to_x+region.width &&
               region.to_y<y+prev.extent.height && y<region.to_y+region.height)
                return fail(error::argument,0,"copy: overlapping destinations");
        }
        auto &copy=copies[index++];
        copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.srcOffset = {std::int32_t(region.x), std::int32_t(region.y), 0};
        copy.dstOffset = {std::int32_t(region.to_x), std::int32_t(region.to_y), 0};
        copy.extent = {region.width, region.height, 1};
        written += std::uint64_t(region.width) * region.height;
    }
    auto commands = static_cast<VkCommandBuffer>(this->commands);
    transition(commands, *source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    transition(commands, *destination, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdCopyImage(commands, source->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, destination->image,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, index, copies.data());
    // Destinations never overlap, so covering the whole area means every texel was written.
    if (source->defined && written == std::uint64_t(destination->width) * destination->height)
        destination->defined = true;
    return {};
}
}
