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
namespace {
void write_image(device::state &s, std::uint32_t binding, std::uint32_t slot, VkImageView view,
                 VkImageLayout layout) noexcept {
    VkDescriptorImageInfo image{VK_NULL_HANDLE, view, layout};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = s.bindless;
    write.dstBinding = binding;
    write.dstArrayElement = slot;
    write.descriptorCount = 1;
    write.descriptorType = binding == 0 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    write.pImageInfo = &image;
    vkUpdateDescriptorSets(s.handle, 1, &write, 0, nullptr);
}
}

result<buffer_handle> device::create(const buffer_desc &d) noexcept {
    s->check_fault()??;
    if (!d.bytes)
        return fail(error::argument, 0, "buffer_desc::bytes");
    auto pool = s->buffer_pools[std::size_t(d.memory)];
    if (!pool)
        return fail(error::memory, 0, "this memory class has no reservation");
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = d.bytes;
    info.usage = VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    info.usage |= vk::usage_flags<vk::buffer_flags>(d.usage);
    auto memory = vk::placement(d.memory);
    memory.pool = pool;
    const auto i = vk::available(s->buffers)??;
    vk::buffer_slot b{};
    VmaAllocationInfo placed{};
    vk::checked::vmaCreateBuffer(s->allocator, &info, &memory, &b.buffer, &b.allocation, &placed)
        ?? vk::as(error::memory, "vmaCreateBuffer");
    b.mapped = static_cast<std::byte *>(placed.pMappedData);
    b.bytes = d.bytes;
    b.memory = d.memory;
    b.usage = d.usage;
    return *s->buffers.emplace(b);
}

result<image_handle> device::create(const image_desc &d) noexcept {
    s->check_fault()??;
    if (!d.width || !d.height || !d.usage)
        return fail(error::argument, 0, "image_desc");
    const bool depth = is_depth(d.pixels);
    if (depth != bool(d.usage & image_usage::depth_target) ||
        (depth && (d.usage & (image_usage::color_target | image_usage::storage))))
        return fail(error::argument, 0, "image_desc: depth_target needs a depth format, without color or storage");
    if (!s->image_pool)
        return fail(error::memory, 0, "images have no reservation");
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = vk::to_vk(d.pixels);
    info.extent = {d.width, d.height, 1};
    if(!d.mips || d.mips>std::bit_width(std::max(d.width,d.height)))
        return fail(error::argument,0,"image_desc: mip count");
    const auto texture=image_usage::sampled|image_usage::copy_dest;
    if(d.mips>1 && d.usage!=texture)
        return fail(error::argument,0,"image_desc: mip chain requires a sampled upload");
    // A 2x2 box is the linear mip filter only for exact halvings in UNORM.
    // Keep odd dimensions and sRGB conversion on the device.
    const bool box=(d.pixels==format::rgba8_unorm || d.pixels==format::bgra8_unorm) &&
                   std::has_single_bit(d.width) && std::has_single_bit(d.height);
    const bool host=s->host_copy && d.usage==texture && s->host_transfer[std::size_t(d.pixels)] &&
                    (d.mips==1 || box);
    if(d.mips>1 && !host) {
        VkFormatProperties2 properties{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2};
        vkGetPhysicalDeviceFormatProperties2(s->physical,info.format,&properties);
        constexpr auto required=VK_FORMAT_FEATURE_BLIT_SRC_BIT|VK_FORMAT_FEATURE_BLIT_DST_BIT|
                                VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        if((properties.formatProperties.optimalTilingFeatures & required)!=required)
            return fail(error::contract,0,"image_desc: linear mip blit");
        info.usage|=VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    }
    info.mipLevels = d.mips;
    info.arrayLayers = 1;
    if(d.samples!=1 && (d.mips!=1 || d.usage!=(depth?image_usage::depth_target:image_usage::color_target) ||
                         !s->info.caps.supports_samples(d.samples,depth)))
        return fail(error::argument,0,"image_desc: multisample attachment");
    info.samples = VkSampleCountFlagBits(d.samples);
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage |= vk::usage_flags<vk::image_flags>(d.usage);
    if(d.samples>1) {
        VkImageFormatProperties props{};
        vk::checked::vkGetPhysicalDeviceImageFormatProperties(s->physical,info.format,info.imageType,
            info.tiling,info.usage,info.flags,&props) ?? vk::as(error::contract,"attachment format");
        if(!(props.sampleCounts&d.samples) || d.width>props.maxExtent.width || d.height>props.maxExtent.height)
            return fail(error::contract,0,"unsupported multisample attachment");
    }
    if (host)
        info.usage |= VK_IMAGE_USAGE_HOST_TRANSFER_BIT;
    auto memory = vk::placement(memory_use::device);
    if(d.dedicated) memory.flags|=VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
    else memory.pool = host ? s->host_image_pool : depth ? s->depth_image_pool : s->image_pool;
    const auto i = vk::available(s->images)??;
    vk::image_slot m{};
    vk::checked::vmaCreateImage(s->allocator, &info, &memory, &m.image, &m.allocation, nullptr)
        ?? vk::as(error::memory, "vmaCreateImage");
    errdefer { vmaDestroyImage(s->allocator, m.image, m.allocation); };
    if (d.usage & (image_usage::color_target | image_usage::sampled | image_usage::storage | image_usage::depth_target)) {
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = m.image;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = info.format;
        view.subresourceRange = {VkImageAspectFlags(depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, d.mips, 0,
                                 1};
        vk::checked::vkCreateImageView(s->handle, &view, nullptr, &m.view)
            ?? vk::as(error::device, "vkCreateImageView");
    }
    if (d.usage & image_usage::sampled)
        write_image(*s, 0, i, m.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (d.usage & image_usage::storage)
        write_image(*s, 1, i, m.view, VK_IMAGE_LAYOUT_GENERAL);
    m.mips = std::uint8_t(d.mips);
    m.samples = std::uint8_t(d.samples);
    m.width = d.width;
    m.height = d.height;
    m.host = host;
    m.depth = depth;
    m.pixels = d.pixels;
    m.usage = d.usage;
    return *s->images.emplace(m);
}


result<pipeline_handle> device::create(const pipeline_desc &d) noexcept {
    s->check_fault()??;
    if(!s->info.caps.supports_samples(d.samples,d.depth.has_value()) ||
       (d.sample_shading && (d.samples==1 || !s->info.caps.sample_shading)))
        return fail(error::argument,0,"pipeline sample count or shading");
    if (!vk::known(d.primitive))
        return fail(error::argument, 0, "pipeline topology");
    constexpr std::uint32_t magic = 0x07230203;
    for (auto code : {d.vertex, d.fragment})
        if (code.size() < 5 || code[0] != magic)
            return fail(error::shader, 0, "SPIR-V header");
    // maintenance5: shader code goes inline in each stage, with no VkShaderModule.
    VkShaderModuleCreateInfo code[2]{{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO},
                                     {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}};
    code[0].codeSize = d.vertex.size_bytes();
    code[0].pCode = d.vertex.data();
    code[1].codeSize = d.fragment.size_bytes();
    code[1].pCode = d.fragment.data();
    VkPipelineShaderStageCreateInfo stages[2]{{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                              {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].pNext = &code[0];
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].pName = "main";
    stages[1].pNext = &code[1];
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].pName = "main";
    if (is_depth(d.color) || (d.depth && !is_depth(*d.depth)))
        return fail(error::argument, 0, "pipeline_desc: formats");
    const VkFormat color = vk::to_vk(d.color);
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &color;
    if (d.depth)
        rendering.depthAttachmentFormat = vk::to_vk(*d.depth);
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = vk::to_vk(d.primitive);
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VkSampleCountFlagBits(d.samples);
    multisample.sampleShadingEnable = d.sample_shading;
    multisample.minSampleShading = d.sample_shading?1.f:0.f;
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState attachment{};
    attachment.colorWriteMask =
        VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    if (d.blend) {
        attachment.blendEnable = VK_TRUE;
        attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        attachment.colorBlendOp = VK_BLEND_OP_ADD;
        attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        attachment.alphaBlendOp = VK_BLEND_OP_ADD;
    }
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &attachment;
    const VkDynamicState dynamic[]{VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT, VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT,
                                   VK_DYNAMIC_STATE_CULL_MODE,           VK_DYNAMIC_STATE_FRONT_FACE,
                                   VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,  VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
                                   VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,  VK_DYNAMIC_STATE_DEPTH_COMPARE_OP};
    VkPipelineDynamicStateCreateInfo state{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    state.dynamicStateCount = std::uint32_t(std::size(dynamic));
    state.pDynamicStates = dynamic;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &rendering;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blend;
    info.pDynamicState = &state;
    info.layout = s->layout;
    const auto i = vk::available(s->pipelines)??;
    vk::pipeline_slot p{};
    vk::checked::vkCreateGraphicsPipelines(s->handle, VK_NULL_HANDLE, 1, &info, nullptr, &p.pipeline)
        ?? vk::as(error::shader, "vkCreateGraphicsPipelines");
    p.color = d.color;
    p.depth = d.depth.has_value();
    p.primitive = d.primitive;
    p.samples = std::uint8_t(d.samples);
    return *s->pipelines.emplace(p);
}

result<sampler_handle> device::create(const sampler_desc &d) noexcept {
    s->check_fault()??;
    VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    info.magFilter = vk::to_vk(d.magnify);
    info.minFilter = vk::to_vk(d.minify);
    info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    info.maxAnisotropy = std::clamp(float(d.anisotropy),1.f,s->info.caps.max_anisotropy);
    info.anisotropyEnable = info.maxAnisotropy>1;
    info.addressModeU = info.addressModeV = info.addressModeW = vk::to_vk(d.wrap);
    info.maxLod = VK_LOD_CLAMP_NONE;
    const auto i = vk::available(s->samplers)??;
    vk::sampler_slot p{};
    vk::checked::vkCreateSampler(s->handle, &info, nullptr, &p.sampler)
        ?? vk::as(error::device, "vkCreateSampler");
    VkDescriptorImageInfo sampler{p.sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = s->bindless;
    write.dstBinding = 2;
    write.dstArrayElement = i;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
    write.pImageInfo = &sampler;
    vkUpdateDescriptorSets(s->handle, 1, &write, 0, nullptr);
    return *s->samplers.emplace(p);
}

static result<VkCommandBuffer> start_staged(device::state *s,std::size_t bytes) noexcept {
    vk::checked::vmaFlushAllocation(s->allocator, s->staging.allocation, 0, bytes)
        ?? vk::as(error::device, "vmaFlushAllocation");
    vk::checked::vkResetCommandPool(s->handle, s->transfers.pool, 0)
        ?? vk::as(error::device, "vkResetCommandPool");
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    auto commands = s->transfers.commands;
    vk::checked::vkBeginCommandBuffer(commands, &begin) ?? vk::as(error::device, "vkBeginCommandBuffer");
    return commands;
}
static result<ticket> finish_transfer(device::state &s, VkCommandBuffer commands) noexcept {
    auto t = submit_commands(s, commands);
    if (!t) return s.poison(t.error());
    s.transfers.last = *t;
    return *t;
}

result<ticket> device::upload(buffer_handle h, std::span<const std::byte> bytes, std::uint64_t offset) noexcept {
    s->check_fault()??;
    if (s->recording) return fail(error::busy, 0, "upload while recording");
    auto b = s->buffers.get(h);
    if (!b) return fail(error::stale, 0, "upload: buffer");
    if (!(b->usage & buffer_usage::copy_dest) || bytes.empty() || offset > b->bytes || bytes.size() > b->bytes - offset)
        return fail(error::argument, 0, "upload: usage or range");
    if(!s->staging.bytes) return fail(error::capacity,0,"upload: no staging buffer");
    ticket last{};
    for(std::size_t at=0;at<bytes.size();at+=s->staging.bytes) {
        const auto part=bytes.subspan(at,std::min<std::size_t>(s->staging.bytes,bytes.size()-at));
        wait(s->transfers.last)??;
        std::memcpy(s->staging.data,part.data(),part.size());
        auto cmd=start_staged(s.get(),part.size())??;
        VkBufferMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
        barrier.buffer = b->buffer;
        barrier.offset = offset + at;
        barrier.size = part.size();
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        barrier.srcAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.bufferMemoryBarrierCount = 1;
        dep.pBufferMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(cmd, &dep);
        VkBufferCopy region{0, offset + at, part.size()};
        vkCmdCopyBuffer(cmd, s->staging.buffer, b->buffer, 1, &region);
        std::swap(barrier.srcStageMask, barrier.dstStageMask);
        std::swap(barrier.srcAccessMask, barrier.dstAccessMask);
        vkCmdPipelineBarrier2(cmd, &dep);
        last=finish_transfer(*s, cmd)??;
    }
    return last;
}

result<ticket> device::upload(image_handle h, std::span<const std::byte> pixels) noexcept {
    image_upload one{h,pixels};
    return upload(std::span{&one,1u});
}

result<ticket> device::upload(std::span<const image_upload> batch) noexcept {
    s->check_fault()??;
    if(s->recording) return fail(error::busy,0,"upload while recording");
    // Validate the entire request before changing any tracked layouts.
    std::size_t scratch_bytes=0,hosts=0;
    ticket readers=0;
    for(auto [h,pixels,pre_mipped]:batch) {
        auto *image = s->images.get(h);
        if (!image)
            return fail(error::stale, 0, "upload: image");
        if (image->depth || image->swapchain)
            return fail(error::argument, 0, "upload: depth or swapchain image");
        if ((image->usage & (image_usage::copy_dest | image_usage::sampled)) != (image_usage::copy_dest | image_usage::sampled))
            return fail(error::argument, 0, "upload: image needs copy_dest and sampled");
        if (pixels.empty() || pixels.size()!=rgba8_mips(image->width,image->height,pre_mipped?image->mips:1).bytes)
            return fail(error::argument, 0, "upload: pixel count");
        if(image->host) {
            ++hosts;
            if(image->layout!=VK_IMAGE_LAYOUT_UNDEFINED) readers=s->next;
            // Each mip is at most half its predecessor, even for a 1 x N chain.
            if(!pre_mipped && image->mips>1) scratch_bytes=std::max(scratch_bytes,pixels.size());
        } else if(std::size_t(image->width)*image->height*4>s->staging.bytes)
            return fail(error::capacity,0,"upload: larger than the staging buffer");
    }
    std::unique_ptr<std::byte[]> scratch;
    if(scratch_bytes) {
        scratch.reset(new(std::nothrow) std::byte[scratch_bytes]);
        if(!scratch) return fail(error::memory,0,"upload: mip chain");
    }
    // All host copies finish before any new submission. Drain prior readers once.
    if(readers) wait(readers)??;
    if(hosts) for(auto [h,pixels,pre_mipped]:batch) {
        auto *image=s->images.get(h);
        if(!image->host) continue;
        if (image->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
            VkHostImageLayoutTransitionInfo layout{VK_STRUCTURE_TYPE_HOST_IMAGE_LAYOUT_TRANSITION_INFO};
            layout.image = image->image;
            layout.oldLayout = image->layout;
            layout.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            layout.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, image->mips, 0, 1};
            vk::checked::vkTransitionImageLayout(s->handle, 1, &layout)
                ?? vk::as(error::device, "vkTransitionImageLayout");
            image->layout = layout.newLayout;
        }
        std::array<VkMemoryToImageCopy,32> regions;
        auto layout=rgba8_mips(image->width,image->height,image->mips);
        auto src=pixels.data();
        auto dst=scratch.get();
        unsigned w=image->width,hgt=image->height;
        for(unsigned level=0;level<image->mips;++level) {
            auto &region=regions[level];
            region={VK_STRUCTURE_TYPE_MEMORY_TO_IMAGE_COPY};
            region.pHostPointer=src;
            region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,level,0,1};
            region.imageExtent={w,hgt,1};
            if(level+1==image->mips) break;
            if(pre_mipped) {
                auto next=layout.levels[level+1];
                src=pixels.data()+next.offset;
                w=next.width;
                hgt=next.height;
                continue;
            }
            reduce_unorm(src,dst,w,hgt);
            src=dst;
            w=std::max(1u,w/2);
            hgt=std::max(1u,hgt/2);
            dst+=std::size_t(w)*hgt*4;
        }
        VkCopyMemoryToImageInfo copy{VK_STRUCTURE_TYPE_COPY_MEMORY_TO_IMAGE_INFO};
        copy.dstImage = image->image;
        copy.dstImageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        copy.regionCount = image->mips;
        copy.pRegions = regions.data();
        vk::checked::vkCopyMemoryToImage(s->handle, &copy) ?? vk::as(error::device, "vkCopyMemoryToImage");
        image->defined = true;
    }
    if(hosts==batch.size()) return ticket{};
    ticket submitted{};
    while(!batch.empty()) {
        // A full chain can exceed staging even when every individual level fits.
        auto first=batch.front();
        auto target=s->images.get(first.image);
        if(!target->host && first.pixels.size()>s->staging.bytes) {
            auto layout=rgba8_mips(target->width,target->height,target->mips);
            for(unsigned i=0;i<target->mips;++i) {
                auto level=layout.levels[i];
                if(s->transfers.last>readers) wait(s->transfers.last)??;
                std::memcpy(s->staging.data,first.pixels.data()+level.offset,level.bytes);
                auto commands=start_staged(s.get(),level.bytes)??;
                if(!i) transition(commands,*target,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                VkBufferImageCopy copy{};
                copy.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,i,0,1};
                copy.imageExtent={level.width,level.height,1};
                vkCmdCopyBufferToImage(commands,s->staging.buffer,target->image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&copy);
                if(i+1==target->mips) transition(commands,*target,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                submitted=finish_transfer(*s,commands)??;
            }
            target->defined=true;
            batch=batch.subspan(1);
            continue;
        }
        // Host-only entries can be interleaved with device uploads.
        std::size_t bytes=0,count=0;
        for(auto [h,pixels,pre_mipped]:batch) {
            if(!s->images.get(h)->host) {
                if(pixels.size()>s->staging.bytes-bytes) break;
                if(!bytes && s->transfers.last>readers) wait(s->transfers.last)??;
                std::memcpy(s->staging.data+bytes,pixels.data(),pixels.size());
                bytes+=pixels.size();
            }
            ++count;
        }
        auto fill=batch.first(count);
        batch=batch.subspan(count);
        if(!bytes) continue;
        auto commands=start_staged(s.get(),bytes)??;
        std::size_t offset=0;
        for(auto [h,pixels,pre_mipped]:fill) {
            auto *image=s->images.get(h);
            if(image->host) continue;
            // Keep the prior reader scope for the write-after-read dependency.
            transition(commands, *image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            if(pre_mipped) {
                auto layout=rgba8_mips(image->width,image->height,image->mips);
                std::array<VkBufferImageCopy,32> copies{};
                for(unsigned i=0;i<image->mips;++i) {
                    auto level=layout.levels[i];
                    copies[i].bufferOffset=offset+level.offset;
                    copies[i].imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,i,0,1};
                    copies[i].imageExtent={level.width,level.height,1};
                }
                vkCmdCopyBufferToImage(commands,s->staging.buffer,image->image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,image->mips,copies.data());
                offset+=pixels.size();
                transition(commands,*image,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                image->defined=true;
                continue;
            }
            VkBufferImageCopy region{};
            region.bufferOffset=offset;
            offset+=pixels.size();
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {image->width, image->height, 1};
            vkCmdCopyBufferToImage(commands, s->staging.buffer, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            // Split the tracked layout only within this upload. Each finished
            // level becomes the source for its successor and then shader-readable.
            auto slice=*image;
            int w=int(image->width),height=int(image->height);
            for(unsigned level=1;level<image->mips;++level) {
                transition(commands,slice,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,level-1,false,1);
                VkImageBlit region{};
                region.srcSubresource={VK_IMAGE_ASPECT_COLOR_BIT,level-1,0,1};
                region.srcOffsets[1]={w,height,1};
                w=std::max(1,w/2);height=std::max(1,height/2);
                region.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,level,0,1};
                region.dstOffsets[1]={w,height,1};
                vkCmdBlitImage(commands,image->image,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               image->image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&region,VK_FILTER_LINEAR);
                transition(commands,slice,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,level-1,false,1);
                slice.layout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            }
            transition(commands,slice,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,image->mips-1,false,1);
            image->layout=slice.layout;
            image->defined = true;
        }
        submitted=finish_transfer(*s,commands)??;
    }
    return submitted;
}
}
