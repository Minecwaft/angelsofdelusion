# aria · Vulkan 1.4 mechanisms: device, memory pools, bindless, recording, presentation

## Cheat Sheet / Trigger Index

| Trigger | Reach for |
|---|---|
| Open the GPU, pick a device | [1](#1-device--selection) `device::open({...})` · `prefer` · `meets_contract` |
| Create images, buffers, pipelines | [2](#2-resources--memory) `gpu.create` · `gpu.make` · `aria::spirv` |
| Record a frame | [3](#3-recording) `gpu.record()` · `begin_rendering` · `push` · `draw_indexed` · `submit` |
| Per-draw data, buffers in shaders | [3](#3-recording) push constants ≤ 256 B · `recorder::allocate` ring · `device::address` |
| Upload textures, mips | [2](#2-resources--memory) `device::upload` · `image_desc::mips` |
| Window swapchain | [4](#4-presentation-ariasurface) `surface::create` · `acquire` · `present` |
| Validation, timings, faults | [5](#5-diagnostics--limits) `device_config::trace` · `measure_cpu` · `measure_gpu` |

## 1. Device & Selection

- Mechanisms only: titles bring SPIR-V and pass structure · no render graphs, materials, cameras, ECS or assets · shared from its first title
- Deps: hoshino (`surface_handles`) + volk, Vulkan headers, VMA from the manifest `aria` feature (`ARIA`, default ON) · only `aria:vk_common` and the `module aria;` units `vk_device/resources/record/swapchain.cpp` name Vulkan types · `vk_impl.cpp` holds Volk/VMA implementations · `vk_common.cppm` models every volk `vkCmd*` pointer (`performs{}`) so recording is effect-checked
- One device per process: `open` loads entry points into volk's global table · a second `open`/`enumerate` → `error::busy`
- `device_config::prefer` = name substring · else `rank`: discrete, then ReBAR/unified, then VRAM · `meets_contract` names the first missing requirement · `.presentation` needs `VK_KHR_swapchain`; maintenance1, present id/wait enabled when offered, reported in `caps` · surface maintenance1 accepted under KHR or EXT
- Host image copy optional: `open` probes memory types and falls back to staging when `HOST_TRANSFER` has no compatible memory type
- Pools and the retirement ring reserved at `open` → creation fails with `error::capacity`, never grows

## 2. Resources & Memory

| Piece | Rule |
|---|---|
| `create(desc)` · `make(desc)` | handle · move-only owner (`get()` borrows, `release()` hands cleanup back) · device stays at one address until owners die |
| `aria::spirv({ #embed "x.spv" })` | compile-time length + magic check |
| Memory | one fixed VMA block per `memory_use` class + images, reserved at `open` (`device_config::*_bytes`) · full → `error::memory` · 0 bytes → unallocatable · image reservation split across distinct probed memory types |
| `image_desc::dedicated` | large, independently resized attachments (still uses an image slot) · replace outside recording: destroy, `device::reclaim()` (waits; keep off the frame path) |
| Bindless | set 0 bound once per command buffer · binding 0 sampled, 1 storage, 2 samplers · partially bound, update-after-bind · `device::index(handle)` stable index · buffers need no descriptors: `device::address` → `buffer_reference` |
| Upload | `device::upload` writes a whole image ready to sample · host copy writes `SHADER_READ_ONLY_OPTIMAL`, returns ticket 0 · `upload(span<image_upload>)` validates all first, one submission per staging fill, wait for the last ticket · never target an image the GPU may still read |
| Cooked mips | `image_upload::pre_mipped` · tight RGBA8 chain from `rgba8_mips` · direct host/staged regions · largest level must fit staging |
| Mips | `image_desc::mips` ≤ `bit_width(max(w,h))`, base pixels by default · power-of-two UNORM on host copy → CPU box averages · else linear GPU blits (odd sizes, sRGB) · `anisotropy` clamped to `caps.max_anisotropy` |
| Depth | `format::d32_sfloat` + `image_usage::depth_target` · `pipeline_desc::depth` · no convention: standard Z clears 1/`less_or_equal`, reverse Z clears 0/`greater_or_equal` |
| MSAA | `caps.supports_samples(4)` · same `samples` (1/2/4) on attachments and pipeline · `caps.sample_shading` · 5th `begin_rendering` arg resolves to single-sample; omit to keep contents |

- Limits: single-layer 2D · four 8-bit color formats + `d32_sfloat` · MSAA attachment-only · mip chains `sampled | copy_dest` · storage images expect `GENERAL` (no recorder call produces it yet) · `open` and creation allocate (startup/loads)

## 3. Recording

```cpp
auto cmd = gpu.record()??;                 // waits for this slot's previous ticket
cmd.begin_rendering(target, {0,0,0,1}, depth, 1.f)??;
cmd.bind(pipeline)??;
cmd.push(constants);                       // trivially copyable, ≤ 256 B, scalar layout in GLSL
cmd.draw_indexed(count, 1, first);
cmd.end_rendering();
auto done = gpu.submit(std::move(cmd))??;
gpu.destroy(target);                       // released once `done` completes
```

- One shared pipeline layout with the 256-byte push range · shaders inline (maintenance5) · dynamic viewport, scissor, cull, winding, topology, depth test/write/compare; `begin_rendering` resets to full target, no culling · `set_depth(test, write, compare)`
- `draw_indexed` precondition on binding state and index capacity · `can_draw_indexed(count, instances, first, first_instance)` for untrusted ranges
- `submit` signals ticket n on one timeline · `record` cycles 2–3 pools, resets, releases resources destroyed before the completed ticket · destroyed during recording → alive until that submission completes · `frame_index` for per-frame title data · staging uploads take tickets, not slots
- Ring: `recorder::allocate`/`upload` bump-allocate in `memory_use::stream` (BAR/ReBAR/unified) with GPU address + mapped bytes · 256-byte rounding · flushed at submit when non-coherent · reused after the ticket
- Dropped recorder closes rendering and submits anyway (and presents a swapchain frame) · submit recorders in recording order, one at a time
- `copy(from, to, image_copy{x,y,w,h,to_x,to_y})` between distinct color images (`copy_source` → `copy_dest`) · ≤ 16 non-overlapping rects · swapchain images carry `copy_source` when supported (glass behind panels) · `copy`, `sample`, `submit` refuse inside rendering
- Recorder calls are `hoshino::hot`, allocation-free (GPU suite: 0 allocations over 16 frames × 1,000 draws)

## 4. Presentation (`aria:surface`)

```cpp
auto view = aria::surface::create(gpu, window.surface())??;
auto image = view.acquire(cmd)??;          // null while minimized
if (image) { cmd.begin_rendering(image, clear, depth, 1.f)??; /* draws */ cmd.end_rendering(); }
view.present(std::move(cmd))??;            // submits; presents if acquired
```

| | Swapchain maintenance1 | Standard WSI |
|---|---|---|
| Old swapchain on resize | destroyed after its last ticket and accepted present fences | `vkDeviceWaitIdle`, then destroyed |
| Present mode change | switched at present, no rebuild | rebuild |
| Pacing | `vkWaitForPresentKHR` `latency` frames back | frame slots only |

- Swapchain images are pool images (count against `device_config::images`, ≤ 8) · `surface::resized` or out-of-date → next `acquire` rebuilds · ≤ 4 retired chains wait; a 5th resize waits on the oldest
- Out-of-date presents carry no fence guarantee and are not waited on · `present_timeout_ns = 0` disables present waits/ids (uncapped or external pacing) · `supports(present_mode::mailbox)` queries the driver; missing modes fall back to FIFO · `surface_status`: mode, rebuilds, suboptimal/out-of-date counts
- Destroy surfaces before the device (fails fast otherwise) · one surface per recorder

## 5. Diagnostics & Limits

- `device_config::trace` = `hoshino::trace_ref<aria::trace_event>`: validation errors/warnings with message id (on the calling thread), rebuilds with extent (`width << 32 | height`), out-of-date results · loader notices counted in `validation_report::notices`
- `measure_cpu` → per-frame QPC durations via `device::costs()` (after present, before record) · `measure_gpu` → timestamp pair per slot, `gpu_nanoseconds(ticket)` before slot reuse (busy/stale) · both off by default
- After a terminal failure operational calls return the original error · fault injection compiled into the test backend only · probe visible to `aria.test` (`friend module`)
- `aria_surface_demo` (`--prefer Radeon`, `--exercise` scripted 500 frames): M toggles FIFO/MAILBOX, B borderless, Esc quits · exits 2 on any validation message · visible-window pacing and live resize are manual checks
- `ctest --preset aria` (no GPU): contract, ranking, handles · `ctest --preset aria-gpu`: byte-exact readbacks vs CPU (clear, depth standard/reverse Z, nearest-sampled bindless texture via BDA from the ring), zero validation messages with sync validation, zero allocations while recording, pool/ring/slot-reuse/dropped-recorder/refusal checks

Build · test · bench: `aria`, `aria-tests`, `aria-bench`, `aria-demo` · `ctest --preset aria` · `ctest --preset aria-gpu`
