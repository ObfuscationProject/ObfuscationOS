# 马良 (Maliang): the graphics API

Status: design only. On 2026-12-18 the owner decided 马良 stays a document for
now: neither the native implementation nor the DXVK-style layer is scheduled
(GRAPHICS.md, stages G1, G2 and G5). No code. In the display-name registry
马良 is the reserved platform name for this API (decision 0008 on the
desktop-apps branch). Stages and gates: [GRAPHICS.md](../plans/GRAPHICS.md).
Kernel and driver side: ObfuscationKernel `docs/plans/GPU.md`.

The name comes from 神笔马良, the boy whose brush made paintings come alive.
It is a promoted platform name, like HarmonyOS's 方舟 or 仓颉. Code
identifiers are English: the library is `maliang`, the C prefix `ml_`, the
C++ namespace `ml`. No internal component gets a name of its own.

## What "native plus a DXVK-like layer" means here (please confirm)

This section records our interpretation of the owner's direction of
2026-12-18:

> 要有马良的原生，但是做一个类似 dxvk 的东西保证运行。

1. **Native 马良** runs on the GPU through the kernel's DRM uAPI, with no
   Vulkan underneath. Its first-class targets are:
   - Intel Xe, through the ported Linux xe driver;
   - virtio-gpu, through the virgl context type;
   - the CPU.
2. **The compatibility layer** is a separate implementation of the same 马良
   API on top of Vulkan, in the way DXVK implements Direct3D on Vulkan. It
   guarantees that a 马良 program runs wherever a Vulkan driver exists but no
   native backend does:
   - other GPUs (NVIDIA, AMD);
   - Venus in a VM;
   - lavapipe;
   - ordinary Linux and Windows hosts, where it ships as a portable library
     beside the application.
3. **Both implementations are held to one conformance suite**, so a program
   cannot tell them apart except by speed and by the feature level reported.
4. **Later, the reverse direction:** Vulkan, GL or Direct3D programs on top
   of native 马良. It is kept brief below because the existing Mesa and
   DXVK paths cover most of it.

## Goals

- **Explicit and modern, and much smaller than Vulkan.** About 25 entry
  points for the core and about 15 objects. Command lists are recorded on
  any thread and submitted with timeline fences. There are no render pass
  objects, no descriptor pools and no memory-type bit masks.
- **Safe by construction where it is cheap.** Usage is declared when a
  resource is created. Hazards inside a command list are resolved by the
  implementation, in the WebGPU model. Validation errors return codes and
  never crash the process.
- **SPIR-V shaders** (Vulkan flavour) as the only programmable input.
- **One C ABI** for native (纯血) and Linux-personality (混血层) programs,
  plus a header-only C++23 layer with concepts.
- **Deterministic level 0.** Fills, blits, nearest-sampled textured quads
  and coverage masks produce bit-identical pixels on every backend that
  claims exactness. That makes the desktop's digests portable from the
  software backend to a GPU.
- **Runs on all ten profiles** through the software backend, and on
  Linux and Windows hosts through the compatibility layer.

## Non-goals

- Tessellation, geometry shaders, mesh shaders, ray tracing, sparse
  resources, multi-GPU, video encode and decode.
- A shading language of our own. SPIR-V comes from existing compilers
  (glslang, DXC, Slang, naga). A language can be considered later, and gets
  no special name unless the owner asks for one.
- Replacing Vulkan or GL for programs that already use them: Mesa provides
  both on the same drivers.
- Fine-grained manual memory management. Sub-allocation is the
  implementation's job.

## Feature levels

| Level | Content | Backends |
| --- | --- | --- |
| 0 | Built-in pipelines only: solid fill, copy and blit, textured quad (nearest and bilinear), 8-bit coverage-mask blend (glyphs), rounded rectangle with a 1 px border, premultiplied source-over. No user shaders | All, the freestanding software backend included |
| 1 | User graphics pipelines (vertex and fragment SPIR-V) and compute pipelines, the binding table, depth/stencil, MSAA ×4, indexed and indirect draws | Native (iris, virgl within its caps, softpipe), compatibility layer |
| 2 | Storage images and atomics in fragment shaders, timestamp queries, a second queue (copy) | iris, compatibility layer on capable drivers |

A device reports the highest level for which it passes the conformance
suite.

## Object model

| Object | Purpose | Notes |
| --- | --- | --- |
| Instance | Library state, backend enumeration | One per process is typical |
| Adapter | A backend plus a device: `native/iris`, `native/virgl`, `native/softpipe`, `vulkan/<deviceName>`, `software` | Properties: backend kind, driver name, feature level, limits, conformance version |
| Device | A logical device on an adapter | Owns the binding-table limits |
| Queue | Submission. One graphics-and-compute queue; an optional copy queue at level 2 | `ml_queue_submit(lists, waits, signals)` |
| Buffer | Linear memory with declared usage (vertex, index, uniform, storage, copy source, copy destination, indirect) and a memory class | `ml_memory_device`, `ml_memory_upload` (host-visible, write-combined), `ml_memory_readback` (host-cached). Mapping is persistent |
| Image | 2D images and 2D arrays, mips, formats from a fixed table (RGBA8 unorm/srgb, BGRA8, R8, RG8, RGBA16F, R32F, D24S8, D32F); declared usage (sampled, storage, color target, depth target, copy) | External import and export (dma-buf on Linux) is an extension, used by the compositor and presentation |
| Sampler | Filter, address mode, LOD clamp | Immutable |
| Shader module | SPIR-V words with an entry point | Validated at creation against the level's allowed capabilities |
| Pipeline | Graphics: shader modules, vertex layout, primitive topology, raster state, per-target formats and blend, depth/stencil format and state. Compute: one module | Created whole: there is no dynamic state except viewport, scissor, blend constant and stencil reference |
| Binding table | Per-draw or per-dispatch slots: 8 uniform buffers, 8 storage buffers, 16 sampled images, 8 storage images, 8 samplers, plus 128 bytes of push constants | Set by commands. SPIR-V uses descriptor set 0, with fixed binding ranges per kind (see "Shader input") |
| Command list | Recorded commands: rendering scopes (`begin_rendering` with attachments and load/store ops), draws, dispatches, copies, binds | Single submission or reusable. The implementation inserts barriers between commands inside a list and at submission |
| Timeline fence | A 64-bit monotonic value: CPU wait and signal, queue wait and signal | Maps to Vulkan timeline semaphores, DRM timeline syncobjs and Gallium fences (with a value table) |
| Surface and swapchain | Presentation to a Wayland `wl_surface` (混血层) or to a seat0 display (fullscreen, lease holder only) | Explained under "Presentation" |

### Synchronization rules

- Inside a command list, commands behave as if executed in order. The
  implementation inserts the minimal barriers, derived from bound and used
  resources: DXVK and WebGPU implementations do this.
- Between command lists on one queue, submission order applies.
- Across queues and with the CPU, only timeline fences synchronize.
- A buffer mapped by the CPU must not be written by the GPU between the
  fence value the CPU waited for and its next submission. Breaking this is
  undefined but memory-safe: no crash and no access to another process's
  memory.

### Presentation

- **Wayland surface.** A swapchain of 2–3 images.
  - Software backend: images are `wl_shm` buffers, and the presented image
    is attached and committed.
  - Hardware backends: images are dma-bufs, presented through
    `zwp_linux_dmabuf_v1`.
  - Pacing follows frame callbacks; FIFO is the only present mode at first.
- **seat0 surface.** For the compositor itself and fullscreen rescue tools.
  The images are seat0 dumb buffers (software), or GPU images copied into
  them until the kernel's seat0 dma-buf import (GPU.md K6). Requires the
  seat0 lease.

## Shader input

- **SPIR-V 1.3 to 1.6, Vulkan environment.**
  - Allowed capabilities per level: level 1 allows `Shader`,
    `ImageQuery`, `MinLod` and `DrawParameters`; level 2 adds
    `StorageImageWriteWithoutFormat` and the atomics.
  - Validation uses SPIRV-Tools (Apache-2.0), a library dependency, with
    our level check on top.
- **Binding convention.** Descriptor set 0 only:
  - bindings 0–7: uniform buffers;
  - 8–15: storage buffers;
  - 16–31: sampled images;
  - 32–39: storage images;
  - 40–47: samplers;
  - push constants: one block of at most 128 bytes.

  A shader that uses anything else is rejected at module creation. The
  rule is simple enough for a Gallium driver (`set_constant_buffer`,
  `set_sampler_views`, `set_shader_buffers`) and for Vulkan (push
  descriptors or one descriptor set per draw).
- **Built-in level-0 pipelines** are defined by the specification, not by
  user SPIR-V. Each implementation provides them: native through internal
  NIR or SPIR-V, the layer through internal SPIR-V, software in C++.

## Interfaces

**C ABI** (`maliang.h`):

- opaque handles;
- creation structs that begin with `uint32_t size` for forward
  compatibility;
- `ml_result` return codes;
- an optional allocation callback;
- no global state;
- symbols versioned (`MALIANG_1.0`).

The same header serves native 纯血 programs (linked against the software
backend; okcrt cannot load Mesa) and 混血层 musl programs (the full
library).

**C++23 header** (`maliang.hpp`, header-only on top of the C ABI):

- move-only RAII handles; errors as `std::expected<T, ml::error>`;
- `std::span` for arrays;
- a `ml::vertex_type` concept that requires a type to provide
  `static constexpr std::array<ml::vertex_attribute, N> attributes` and to
  be standard-layout, so a pipeline's vertex layout is derived from the C++
  type at compile time;
- `ml::push_constants` constrained to trivially copyable types of at most
  128 bytes.

The freestanding subset (no exceptions, no RTTI, no allocation in headers)
is what the software core uses. It follows the project's static-dispatch
rule: backends inside one library are selected at runtime (a real runtime
boundary, so virtual), while the software rasterizer's inner loops are
templates over pixel formats.

## Implementations

### Native backends: reuse Mesa

The native targets need a SPIR-V front-end, an Intel shader compiler,
Intel surface layout, a virgl command encoder, buffer management on DRM,
and a CPU fallback. Mesa (MIT) has all of them. Three ways to build
native 马良 compare as follows:

| Approach | What we write | Reused from Mesa | Backends obtained | Estimate (new lines) |
| --- | --- | --- | --- | --- |
| **A. A Mesa Gallium frontend** (`src/gallium/frontends/maliang`), beside the existing frontends (GL, Rusticl, Nine) | The API objects, command-list recording replayed on a `pipe_context`, the level-0 pipelines as NIR, SPIR-V binding remap, fence value tables, Wayland/seat0 presentation through the DRI and winsys interfaces | `spirv_to_nir`, NIR and its passes, every Gallium driver with its compiler (iris → brw and ISL on the xe or i915 KMD; virgl → its encoder and winsys; softpipe and llvmpipe → CPU; zink → any Vulkan; d3d12 → WSL and Windows) | Xe (iris), virtio-gpu (virgl), CPU (softpipe), plus zink and d3d12 for free | 15–25k |
| B. Explicit drivers on Mesa's lower layers (like a small ANV per GPU) | Per-GPU command emission, state, memory management, synchronization; a virgl encoder user | brw, ISL, blorp, intel common, NIR, the Vulkan runtime's utilities | Xe, virtio-gpu (virgl) | 80–120k (Intel alone 50–80k) |
| C. Standalone, without Mesa | All of B, plus an Intel shader compiler (Mesa's brw is about 100k lines) and a SPIR-V front-end | none | Xe, virgl | 150k+ |

**Recommendation: A.** Gallium already abstracts exactly the three native
targets, and its drivers are where Intel's and virgl's hardware knowledge
lives.

The costs:

- Gallium is stateful and implicitly synchronized. Command lists are
  recorded in 马良's own format and replayed on a context at submission;
  there are no GPU-side secondary command buffers.
- Timeline values map onto `pipe_fence_handle`s.
- Level 2 depends on driver caps: iris has them; virgl only partly.
- The frontend is carried as a patch queue in the Mesa port until it is
  stable enough to propose upstream (GRAPHICS.md decision G-c).

**Venus.** The Venus protocol is serialized Vulkan, so 马良 on Venus is by
definition the compatibility layer running in the guest, not a native
backend. With virtio-gpu DRM native contexts (GRAPHICS.md G9), a guest on a
Linux host with an Intel GPU runs iris itself, and native 马良 works there
through approach A unchanged.

**A direct virtio-gpu or Xe backend without Mesa?** Not worth it.
Everything such a backend needs (a shader compiler, surface layout, an
encoder) is what approach C would rewrite. The DRM uAPI is already
consumed by Mesa's winsys code.

### The compatibility layer: 马良 on Vulkan (DXVK-style)

- **Implementation.** A standalone C++23 library implementing `maliang.h`
  on Vulkan 1.3 with: dynamic rendering, synchronization2, timeline
  semaphores, push descriptors (`VK_KHR_push_descriptor`, core in 1.4),
  and `VK_EXT_external_memory_dma_buf` for import and export on Linux.
- **Builds** for the OS (musl, 混血层), Linux hosts (glibc) and Windows
  (MinGW and MSVC). Like DXVK, it can be shipped beside an application.
- **Shaders.** User SPIR-V passes through, after a check against the
  binding convention (descriptor set 0 maps directly). The level-0
  pipelines are internal SPIR-V.
- **Barriers** come from per-resource usage tracking inside each command
  list. DXVK's approach is the reference; no DXVK code is needed (DXVK is
  zlib-licensed, so its utilities could be reused).
- **Size:** 15–25k lines.

An alternative was weighed and rejected for the portable library: approach
A's Gallium frontend running on Mesa's zink driver. That would make the
layer free on any Vulkan, but it would drag Mesa onto every host and tie
the guarantee to the same code as the native path. That route stays
available as an extra configuration, and the conformance suite runs it as
a cross-check.

### The software backend

- A C++23 rasterizer for level 0, with a freestanding core:
  - no libc beyond `mem*`;
  - integer coordinates with fixed rounding rules;
  - endian-neutral pixel access;
  - templates over formats.
- It runs on all ten profiles, in 纯血 and 混血层 programs, and is
  bit-exact by specification.
- Level 1 on the CPU is provided by native 马良 on softpipe (or llvmpipe)
  where Mesa runs. The software backend does not grow a SPIR-V interpreter
  unless 纯血 programs need shaders.
- **The kernel GUI** is a rescue diagnostic (kernel AGENTS.md), and the
  kernel cannot consume ObfuscationOS code. If the owner wants the kernel's
  rescue GUI to use the level-0 core, that core moves into the kernel
  repository and is exported through the SDK. The default is no: the rescue
  GUI keeps its own blitter.

## How a program gets native or the layer

The library enumerates adapters and orders them by default as:

1. native hardware (iris, virgl);
2. Vulkan hardware through the layer;
3. native CPU at level 1 (softpipe, llvmpipe);
4. Vulkan CPU through the layer (lavapipe);
5. software at level 0.

A program can:

- ask for a minimum feature level; adapters below it are skipped;
- pick an adapter by kind or name;
- be overridden by the user with `MALIANG_BACKEND=native|vulkan|software`
  and `MALIANG_ADAPTER=<substring>`, for testing and as an escape hatch.

The choice is reported in the device properties and in a startup log line,
so a bug report always names the backend.

On a Windows or Linux host outside the OS, the library contains only the
compatibility layer and the software backend. Native backends exist where
the OS's Mesa port, or another Mesa with the 马良 frontend, is installed.

## Conformance suite

There is one suite (no special name): scenes described as data (commands
plus inputs), with expected images and digests.

- **Rules.** Level-0 scenes marked exact must match the software backend's
  digest bit for bit on every backend claiming level 0. That holds for
  fills, copies, nearest sampling and coverage masks, with the rounding
  rules the specification fixes; blends that do not round identically on
  GPUs are tolerance scenes instead. Every other scene carries a per-scene
  tolerance (maximum channel error, error-pixel count), plus API behaviour
  tests: error codes, fence semantics, mapping rules.
- **Where it runs:**
  - Hosted CI: software, and the layer on lavapipe.
  - QEMU guests: software on all ten profiles (G1); native virgl and the
    layer on Venus (G5, G6).
  - Physical: native iris and the layer on ANV (G7).
- **Keeping the two implementations in step.** Every change to either
  implementation runs the suite on software, the layer on lavapipe and at
  least one native backend (native on softpipe needs no GPU). A backend
  claims a level only while it passes that level. A difference between
  native and the layer is a bug in one of them, settled by the
  specification text, not by majority.

## Adoption by okgui and the compositor

- **okgui** (C11) keeps its canvas API. Its operations map one-to-one onto
  level-0 pipelines:
  - fills;
  - frames;
  - glyph coverage, uploaded from the FreeType glyph cache to an R8 atlas
    image;
  - blits.

  Steps:
  1. The 马良 software backend must reproduce okgui's reference renderer
     digests exactly (the desktop-apps tests).
  2. okgui then draws through 马良, with software as the default.
  3. On a hardware adapter okgui presents through a 马良 Wayland swapchain
     instead of its `wl_shm` pool.

  The art direction (flat fills, 1 px lines, hard shadows, no blur) is
  level 0 by design.
- **The compositor** gains a renderer interface with two implementations:
  the existing pixman path and 马良. The 马良 renderer:
  - imports client dma-bufs as external images;
  - composes the damaged region;
  - presents through a seat0 swapchain, copying until K6.

  The GLES2 renderer in GRAPHICS.md G4 comes first because it needs only
  Mesa. Once G5 passes, the 马良 renderer replaces it, so the compositor
  ends with pixman and 马良.

## Later: translation front-ends into 马良

Most programs that use other APIs already have a path in this OS that
does not involve 马良:

- GL and GLES through Mesa's drivers;
- Vulkan through ANV or Venus;
- Direct3D 9 to 11 through DXVK (zlib licence) and Direct3D 12 through
  VKD3D-Proton (LGPL-2.1), both on Vulkan;
- GL on any Vulkan through zink (Mesa, MIT).

Translation into 马良 pays off only where 马良 runs and those paths do not:

- **Software-only and big-endian profiles** (level 0): a small 2D-canvas
  or GLES2-subset front-end could serve simple programs there. Worth a look
  after G1.
- **virgl-only guests**: GL already runs natively there, so nothing is
  needed.
- **Vulkan on 马良**: never. Vulkan is the larger API; that would be a
  translation backwards.

So the recommendation is to reuse DXVK, VKD3D-Proton and zink unchanged on
Vulkan, and to write a 马良 front-end only for a concrete program that needs
one on a level-0-only profile.

## API sketch

```c
/* maliang.h (excerpt; the ML_* constants and destroy calls are omitted) */
typedef struct ml_instance_t *ml_instance;
typedef struct ml_device_t *ml_device;
typedef struct ml_queue_t *ml_queue;
typedef struct ml_buffer_t *ml_buffer;
typedef struct ml_image_t *ml_image;
typedef struct ml_sampler_t *ml_sampler;
typedef struct ml_shader_t *ml_shader;
typedef struct ml_pipeline_t *ml_pipeline;
typedef struct ml_cmdlist_t *ml_cmdlist;
typedef struct ml_fence_t *ml_fence;
typedef struct ml_swapchain_t *ml_swapchain;

typedef enum ml_result { ML_OK = 0, ML_ERROR_INVALID = -1, ML_ERROR_OUT_OF_MEMORY = -2,
                         ML_ERROR_DEVICE_LOST = -3, ML_ERROR_UNSUPPORTED = -4 } ml_result;

typedef struct ml_device_desc { uint32_t size; uint32_t min_level; const char *adapter; } ml_device_desc;
ml_result ml_instance_create(ml_instance *out);
ml_result ml_device_create(ml_instance, const ml_device_desc *, ml_device *out, ml_queue *queue);

typedef struct ml_buffer_desc { uint32_t size; uint32_t usage; uint32_t memory; uint64_t bytes; } ml_buffer_desc;
typedef struct ml_image_desc { uint32_t size; uint32_t usage; uint32_t format;
                               uint32_t width, height, layers, mips, samples; } ml_image_desc;
ml_result ml_buffer_create(ml_device, const ml_buffer_desc *, ml_buffer *out);
void *ml_buffer_map(ml_buffer);
ml_result ml_image_create(ml_device, const ml_image_desc *, ml_image *out);
ml_result ml_shader_create(ml_device, const uint32_t *spirv, size_t words, const char *entry, ml_shader *out);
typedef struct ml_sampler_desc { uint32_t size; uint32_t filter; uint32_t address; } ml_sampler_desc;
ml_result ml_sampler_create(ml_device, const ml_sampler_desc *, ml_sampler *out);

typedef struct ml_vertex_attribute { uint32_t location, format, offset; } ml_vertex_attribute;
typedef struct ml_graphics_pipeline_desc {
    uint32_t size; ml_shader vertex, fragment;
    uint32_t stride; uint32_t attribute_count; const ml_vertex_attribute *attributes;
    uint32_t topology; uint32_t color_format; uint32_t blend; /* ML_BLEND_NONE, _PREMULTIPLIED_OVER */
} ml_graphics_pipeline_desc;
ml_result ml_pipeline_create_graphics(ml_device, const ml_graphics_pipeline_desc *, ml_pipeline *out);

typedef struct ml_color_attachment { ml_image image; uint32_t load, store; float clear[4]; } ml_color_attachment;
ml_result ml_cmdlist_create(ml_device, ml_cmdlist *out);
void ml_cmd_copy_buffer_to_image(ml_cmdlist, ml_buffer, uint64_t offset, uint32_t row_bytes, ml_image);
void ml_cmd_begin_rendering(ml_cmdlist, uint32_t count, const ml_color_attachment *);
void ml_cmd_bind_pipeline(ml_cmdlist, ml_pipeline);
void ml_cmd_bind_vertex_buffer(ml_cmdlist, ml_buffer, uint64_t offset);
void ml_cmd_bind_sampled_image(ml_cmdlist, uint32_t slot, ml_image);
void ml_cmd_bind_sampler(ml_cmdlist, uint32_t slot, ml_sampler);
void ml_cmd_push_constants(ml_cmdlist, const void *data, uint32_t bytes);
void ml_cmd_draw(ml_cmdlist, uint32_t vertices, uint32_t instances);
void ml_cmd_end_rendering(ml_cmdlist);
ml_result ml_cmdlist_finish(ml_cmdlist);

typedef struct ml_fence_point { ml_fence fence; uint64_t value; } ml_fence_point;
ml_result ml_queue_submit(ml_queue, uint32_t lists, const ml_cmdlist *,
                          uint32_t waits, const ml_fence_point *, uint32_t signals, const ml_fence_point *);
ml_result ml_fence_wait(ml_fence, uint64_t value, uint64_t timeout_ns);

ml_result ml_swapchain_acquire(ml_swapchain, ml_image *image, ml_fence_point *ready);
ml_result ml_swapchain_present(ml_swapchain, ml_fence_point rendered);
```

Example: clear the window and draw one textured quad. Error handling and
object destruction are left out. The SPIR-V comes from any GLSL compiler:
the vertex shader passes position and UV through, and the fragment shader
samples binding 16 with the sampler at binding 40.

```c
struct vertex { float x, y, u, v; };
static const struct vertex quad[4] = {
    {-0.5f, -0.5f, 0, 0}, {0.5f, -0.5f, 1, 0}, {-0.5f, 0.5f, 0, 1}, {0.5f, 0.5f, 1, 1}};

void draw_frame(ml_device dev, ml_queue q, ml_swapchain sc, ml_fence fence, uint64_t *tick,
                ml_shader vs, ml_shader fs, const uint32_t *rgba, uint32_t w, uint32_t h)
{
    ml_buffer vbo, staging;
    ml_buffer_create(dev, &(ml_buffer_desc){sizeof(ml_buffer_desc), ML_USAGE_VERTEX, ML_MEMORY_UPLOAD,
                                            sizeof quad}, &vbo);
    memcpy(ml_buffer_map(vbo), quad, sizeof quad);
    ml_buffer_create(dev, &(ml_buffer_desc){sizeof(ml_buffer_desc), ML_USAGE_COPY_SRC, ML_MEMORY_UPLOAD,
                                            (uint64_t)w * h * 4}, &staging);
    memcpy(ml_buffer_map(staging), rgba, (size_t)w * h * 4);

    ml_image texture;
    ml_image_create(dev, &(ml_image_desc){sizeof(ml_image_desc), ML_USAGE_SAMPLED | ML_USAGE_COPY_DST,
                                          ML_FORMAT_RGBA8_UNORM, w, h, 1, 1, 1}, &texture);
    ml_sampler linear;
    ml_sampler_create(dev, &(ml_sampler_desc){sizeof(ml_sampler_desc), ML_FILTER_LINEAR,
                                              ML_ADDRESS_CLAMP}, &linear);

    const ml_vertex_attribute attrs[] = {{0, ML_FORMAT_RG32_FLOAT, 0}, {1, ML_FORMAT_RG32_FLOAT, 8}};
    ml_pipeline pipe;
    ml_pipeline_create_graphics(dev, &(ml_graphics_pipeline_desc){
        sizeof(ml_graphics_pipeline_desc), vs, fs, sizeof(struct vertex), 2, attrs,
        ML_TOPOLOGY_TRIANGLE_STRIP, ML_FORMAT_BGRA8_UNORM, ML_BLEND_PREMULTIPLIED_OVER}, &pipe);

    ml_image target;
    ml_fence_point ready;
    ml_swapchain_acquire(sc, &target, &ready);

    ml_cmdlist cl;
    ml_cmdlist_create(dev, &cl);
    ml_cmd_copy_buffer_to_image(cl, staging, 0, w * 4, texture);   /* barrier inserted by the library */
    ml_color_attachment color = {target, ML_LOAD_CLEAR, ML_STORE_STORE, {0.086f, 0.102f, 0.141f, 1.0f}};
    ml_cmd_begin_rendering(cl, 1, &color);
    ml_cmd_bind_pipeline(cl, pipe);
    ml_cmd_bind_vertex_buffer(cl, vbo, 0);
    ml_cmd_bind_sampled_image(cl, 16, texture);
    ml_cmd_bind_sampler(cl, 40, linear);
    ml_cmd_draw(cl, 4, 1);
    ml_cmd_end_rendering(cl);
    ml_cmdlist_finish(cl);

    ml_fence_point done = {fence, ++*tick};
    ml_queue_submit(q, 1, &cl, 1, &ready, 1, &done);
    ml_swapchain_present(sc, done);
}
```

The clear colour is the art direction's `ink` (#161A24). The same frame
in the C++ layer:

```cpp
struct vertex {
    float x, y, u, v;
    static constexpr std::array attributes{ml::attr(&vertex::x, 0, ml::format::rg32_float),
                                           ml::attr(&vertex::u, 1, ml::format::rg32_float)};
};
static_assert(ml::vertex_type<vertex>);

auto pipe = dev.graphics_pipeline<vertex>({.vertex = vs, .fragment = fs,
                                           .topology = ml::topology::triangle_strip,
                                           .color = ml::format::bgra8_unorm,
                                           .blend = ml::blend::premultiplied_over}).value();
auto cl = dev.command_list().value();
cl.render({ml::clear(target, theme::ink)}, [&](ml::render_pass &rp) {
    rp.bind(pipe).vertices(vbo).sampled(16, texture).sampler(40, linear).draw(4);
});
queue.submit(cl, {ready}, {fence.next()});
```

## Sizes and stages

| Part | Estimate (new lines) | Stage (GRAPHICS.md) |
| --- | --- | --- |
| C ABI, C++ header, validation, adapter selection | 5–8k | G1 |
| Software backend (level 0) | 6–10k | G1 |
| Conformance suite and scene data | 5–8k plus images | G1, grows with every stage |
| Compatibility layer on Vulkan | 15–25k | G2 |
| Native Gallium frontend | 15–25k | G5 (virgl), G7 (iris) |
| Wayland and seat0 presentation | 2–4k | G1 (shm), G4/G5 (dma-buf) |

The order is: software first, so that the API and the digests are settled
on every profile. The layer comes next, because it validates the explicit
model against a real explicit API and gives hosts a working 马良 before the
OS has any GPU driver. Native on virtio-gpu follows, then native on Xe.
