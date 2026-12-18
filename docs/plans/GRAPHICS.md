# Graphics plan: Mesa, EGL/Vulkan, 马良 and the GPU stages

Status: design and feasibility, 2026-12-18. Nothing here is implemented.

**Decisions taken on 2026-12-18 (the owner):**

- **马良 stays a design document for now.** Stages G1, G2 and G5 and decision G-c are deferred. The GPU path that goes ahead is G3, G4, G6 and later G7 and G8: Linux DRM drivers through the compatibility layer, with Mesa GL/Vulkan on top. okgui keeps its own software canvas.
- **Port xe, not i915.** Kernel GPU.md has the route.
- **Rebuild the SysToolchain QEMU** with virglrenderer and Venus.
- **Defer the bare-metal lane.** This also defers G7 and G8.
- **Imported Linux code may stay in C.**
- **`/dev/displayN` moves off major 226** so that DRM nodes can use it (display UAPI version 2, kernel K2).

| Document | Covers |
| --- | --- |
| ObfuscationKernel `docs/plans/GPU.md` | Kernel side: the native driver interfaces, the DRM uAPI routing, virtio-gpu 3D per board, the Intel Xe licence route and firmware, the bare-metal lane, the decisions requested |
| [`docs/design/MALIANG.md`](../design/MALIANG.md) | The project's graphics API |
| This plan | The userland port, the integration with the compositor and clients, the numbered stages with their guest gates, and what runs on each of the ten profiles |

Base: OS main `08d39dd` (SDK module ABI 88). The plan assumes three open
branches have merged:

- the compositor (`feat/compositor`, `feat/compositor-2`);
- shared musl and `dlopen` (WT3.1: `feat/shared-musl-loader`, kernel `feat/shared-loader-support`);
- the kernel desktop ABI (module ABI 90).

## Ownership

ObfuscationOS owns:

- the Linux driver adaptation (`compat/linux` grows from today's models
  into the Linux kernel-API layer);
- the imported Linux DRM core and drivers, as external driver modules (the
  import, licence scan and patch queue are described in the kernel's
  GPU.md);
- Mesa, libdrm and the Vulkan loader as musl ports for the Linux
  personality;
- 马良;
- the compositor's GPU path.

The kernel provides the native interfaces and the uAPI routing. No kernel
source is compiled here.

## Mesa port

| Item | Plan |
| --- | --- |
| Version | Mesa **26.3.x** (26.3.2 released 2026-12-09), pinned by archive SHA-256 like the other ports. Follow 26.3 point releases, then move to the next stable branch per stage. 26.3 needs meson ≥ 1.5.0 (main needs ≥ 1.7.0) |
| Build | Mesa's meson as a host tool, driven by an xmake task (`mesa-build`, beside `compositor-build`) with a generated cross file whose compilers are `tools/musl_cc.py` per profile. Mesa's generated sources (mako, bison/flex) make explicit source lists unrealistic. This deviates from the explicit-list practice of `tools/build_compositor.py` (decision G-a). The host tools (python3 with mako and pyyaml, meson, ninja, bison, flex, and glslang if a selected driver needs it) are recorded in the port manifest |
| Linkage | Shared: `libEGL`, `libGLESv2`, `libgbm`, `libgallium-*.so`, Vulkan ICDs. Mesa loads its drivers with `dlopen`, so WT3.1 is a hard prerequisite. No glvnd (`-Dglvnd=disabled`) |
| libdrm | Core library only (`-Dintel=disabled -Damdgpu=disabled …`); Mesa's virgl, Venus, iris and ANV use the core API. The version is whatever Mesa 26.3's `meson.build` requires, pinned at port time. Discovery goes through `/sys/dev/char/226:*` (kernel GPU.md row 16); no udev |
| Vulkan loader | Khronos Vulkan-Loader (Apache-2.0, compatible with GPL-3.0) and Vulkan-Headers, pinned. The loader builds with CMake as a host tool |
| Other dependencies | expat and zlib (zstd optional); wayland 1.26.0 and wayland-protocols 1.50, already pinned for the compositor (check against Mesa's minimums at pin time) |
| LLVM | **None in the guest.** virgl, Venus and softpipe need no LLVM. iris and ANV compile shaders at runtime with Mesa's own Intel compiler (brw), but build their internal OpenCL C kernels with `mesa_clc`, which needs LLVM, libclc and SPIRV-LLVM-Translator at build time. Build `mesa_clc` (and the precompiled kernels) on the host and pass `-Dmesa-clc=system` |
| llvmpipe / lavapipe | Not needed by any gate. The CPU paths are 马良's software backend and Mesa softpipe. lavapipe would give a guest CPU Vulkan, but needs LLVM ported to musl on each profile (LLVM has backends for all ten architectures; ORC JIT maturity varies on PPC32, MIPS and LoongArch). On hosts it is already available and serves the 马良 layer's tests. Decision G-b: defer |
| Platforms | EGL `surfaceless` (offscreen gates), `drm` through GBM on the render node (compositor allocations), `wayland` (clients). No X11 |

Drivers per stage (meson options from Mesa `meson.options`):

| Stage | `gallium-drivers` | `vulkan-drivers` | Notes |
| --- | --- | --- | --- |
| G4 | `virgl`, `softpipe` | — | softpipe tests EGL/GBM/Wayland on profiles without virgl |
| G5 | as G4, plus the 马良 Gallium frontend | — | MALIANG.md |
| G6 | as G5 | `virtio` (Venus) | Needs the QEMU rebuild (kernel GPU.md decision 3) |
| G7 | `iris` added | `intel` (ANV) added | x86_64 only, bare metal |
| G9 (optional) | `llvmpipe`, `zink` | `swrast` (lavapipe) | LLVM port; zink gives GL on Venus or ANV |

Big-endian profiles (mips, mips64, ppc): Mesa's virgl command stream and
much of softpipe assume little-endian. The port still builds there. Their
gates run and record the result. The guaranteed path on those profiles is
马良's software backend.

## Integration

### EGL, GBM and Wayland

- **Compositor.** The compositor keeps the seat0 lease, the seat0 dumb
  buffers and the pixman renderer, which stays the default and the
  fallback on every profile. A second renderer is added:
  - GLES2 through EGL on GBM over the render node;
  - selected at start when a render node and a working EGL exist;
  - it imports client buffers through `zwp_linux_dmabuf_v1` (version 4,
    with default feedback naming the render node);
  - it composes into a GBM buffer object.
- **Present.** Until kernel K6 (seat0 dma-buf import), the composed buffer
  is copied into the leased dumb buffer: mmap of its dma-buf bracketed by
  `DMA_BUF_IOCTL_SYNC`, then a damaged-rectangle copy. After K6 the GBM
  buffer is presented directly. The present, vblank and frame-callback
  logic in `apps/compositor` does not change.
- **Synchronization.**
  - Implicit sync works through dma-buf reservation fences (the imported
    `dma-resv`) and `DMA_BUF_IOCTL_EXPORT_SYNC_FILE`.
  - Explicit sync (`wp_linux_drm_syncobj_v1`, timeline syncobjs) follows
    once D4 of the kernel's DRM subset is in.
- **Clients.** Mesa's EGL Wayland platform; `wl_drm` is not offered.
  Software clients keep `wl_shm`.
- **okgui** stays on its own canvas until 马良 adoption (MALIANG.md).

### Vulkan WSI

Mesa's common WSI:

- `VK_KHR_wayland_surface` for clients, which present through
  `zwp_linux_dmabuf_v1` and fall back to `wl_shm` for CPU drivers;
- `VK_EXT_headless_surface` for offscreen gates.

There is no `VK_KHR_display`, because userland has no KMS (kernel GPU.md
D6).

## Stages and gates

The stage order follows dependencies:

- G1 and G2 need no kernel work. They fix the 马良 API and its conformance
  suite against a CPU implementation and a real explicit API before
  anything depends on them.
- G3–G5 build the Linux DRM path on virtio-gpu in QEMU, where every
  failure is debuggable.
- Venus (G6) waits for the SysToolchain QEMU decision and a host Vulkan
  driver.
- Xe (G7, G8) waits for the bare-metal lane.

Native 马良 on virtio-gpu (G5) comes before Venus, because it runs on the
virgl path that G4 brings up and that this host has been shown to support.

Every gate records `scope=model` (hosted), `scope=hardware` (QEMU devices)
or `scope=physical` (the owner's machine). Receipts go to
ObfuscationEvidence, never into this tree.

| Stage | Content | Depends on | Guest gate |
| --- | --- | --- | --- |
| **G1** 马良 software (deferred) | The 马良 C ABI and C++ header; the software backend (feature level 0); the conformance suite; okgui's canvas reproduced through 马良 | WT3.1 for the shared library form (a static archive works before) | A `maliang-probe` program renders the suite's level-0 scenes offscreen on all ten profiles. Each scene's SHA-256 equals the hosted reference, bit-exact, on little- and big-endian profiles alike |
| **G2** 马良 on Vulkan (the compatibility layer; deferred) | The DXVK-style library on Vulkan 1.3, built for Linux (glibc and musl) and Windows | G1 | Hosted, not in a guest: the suite through the layer on lavapipe and on the host's real GPUs (this machine: Intel ARL iGPU and RTX 5090 under Windows; a Linux host with a GPU). Level-0 digests equal G1's where the suite marks a scene exact, and lie within its tolerance otherwise. The Windows build runs the same suite |
| **G3** Linux DRM adaptation and virtio-gpu | Kernel K1, K2 and the virtio part of K3; the compatibility layer, DRM core, dma-buf/fence/sync_file and the virtio-gpu DRM driver as modules | Kernel K1–K3 | x86_64 first, then every virgl-capable profile. A `drmprobe` program prints `driver=virtio_gpu`, `3d_features=1`, the supported capsets and the VIRGL2 caps renderer string (the form recorded in the kernel's virgl probe). It then checks: a resource exported as a dma-buf, passed to a second process over `SCM_RIGHTS`, imported and mapped with equal bytes; a timeline syncobj signalled and waited; a sync_file polled. The 2D seat0 path still passes `scripts/test_display_input.py` with the DRM stack loaded |
| **G4** Mesa virgl GL | Mesa (virgl and softpipe), libdrm, EGL/GBM/Wayland; the compositor's GLES2 renderer | G3, WT3.1 | An `eglprobe` program prints `EGL_VENDOR=Mesa` and `GL_RENDERER=virgl (…)`, naming the host renderer. It renders a fixed GLES2 scene offscreen (surfaceless, FBO, `glReadPixels`) with a digest within the scene's tolerance of the reference. A Wayland GL client is presented by the compositor through `zwp_linux_dmabuf_v1`, and a QMP screendump shows its pattern. Profiles without virgl run the same probe on softpipe and record the result |
| **G5** Native 马良 on virtio-gpu (deferred) | The 马良 Gallium frontend in the Mesa port, on virgl | G4 | `maliang-probe` reports `backend=native driver=virgl` and passes the suite at the feature levels virgl supports, against the G1/G2 references |
| **G6** Venus Vulkan | Mesa `virtio` Vulkan, Vulkan-Loader; QEMU with Venus, blob and hostmem | G3, SysToolchain QEMU, a host Vulkan driver | A `vkprobe` program prints `deviceName=Virtio-GPU Venus (…)` and renders a fixed scene headless with a digest within tolerance. `maliang-probe` with `backend=vulkan` passes the suite on Venus |
| **G7** Xe render (bare metal) | Kernel K3 (MSI-X), K4; the xe module (render), firmware package; Mesa iris and ANV; the GOP framebuffer as seat0 scanout | G3, G4, the bare-metal lane | `scope=physical`: kernel gates X0–X2. `drmprobe` reports `driver=xe` and the engine list. `eglprobe` reports `GL_RENDERER=Mesa Intel(R) Graphics (ARL)`. `vkprobe` reports the ANV device. Offscreen digests are within tolerance of the virtio references, and `maliang-probe` passes natively on iris and through the layer on ANV |
| **G8** Xe display | The xe display stage; the seat0 scanout bridge; DMC | G7 | Kernel gate X3: the compositor presents on the physical monitor through seat0, the scanout buffer's readback digest equals the composed frame, and the operator confirms the picture |
| **G9** Later | Translation front-ends (MALIANG.md); llvmpipe and lavapipe (LLVM); zink; DRM native contexts (the guest's iris/ANV on a Linux host's Intel GPU) | as needed | Set when opened |

## The ten-profile story

No profile is dropped. Each backend runs where its hardware or emulation
exists, and the software path runs everywhere.

| Profile | 马良 software (level 0) | Mesa softpipe (GL) | virtio-gpu 3D in QEMU (virgl G3–G5) | Venus (G6) | Xe (G7–G8) | 马良 layer on Vulkan |
| --- | --- | --- | --- | --- | --- | --- |
| x86_64 | Yes | Yes | Yes (reference) | Yes | Yes, bare metal (the owner's ARL desktop) | Venus and ANV |
| i386 | Yes | Yes | Yes | Constrained (small hostmem below 4 GiB) | No: xe needs 64-bit (46-bit DMA mask) | Venus if it works |
| aarch64 | Yes | Yes | Yes (`virtio-gpu-gl-device`) | After the PCIe window or MMIO shared memory is confirmed | No Intel iGPU; a discrete Arc card would need its own lane | Venus later |
| arm32 | Yes | Yes | Yes | As aarch64, with 32-bit limits | No | — |
| rv64 | Yes | Yes | Yes | As aarch64 | No | Venus later |
| rv32 | Yes | Yes | Yes | As arm32 | No | — |
| loongarch64 | Yes | Yes | Yes (PCI) | Yes | No | Venus |
| mips | Yes | Best effort (big-endian) | Not expected (big-endian virgl stream) | No | No | — |
| mips64 | Yes | Best effort | Not expected | No | No | — |
| ppc | Yes | Best effort | Not expected | No | No | — |

Why each column is what it is:

- **马良 software** is endian-clean integer code. It is the only path that
  also serves native (纯血) programs, which cannot load Mesa.
- **virtio-gpu 3D** depends on the QEMU board's transport and on a
  little-endian guest.
- **Venus** depends on mapping a large host-visible window.
- **Xe** is hardware-specific: an x86_64 integrated GPU on a machine the
  project can boot.
- **Hosts.** The 马良 compatibility layer also runs outside the OS, on any
  Linux or Windows host with Vulkan, which is the point of the DXVK-style
  design.

The CI fast lane (x86_64, arm32, ppc) runs G1 everywhere. It runs G3–G5 on
x86_64 and arm32, and records ppc's expected virgl result.

## Decisions requested (userland)

- **G-a.** Build Mesa (and Vulkan-Loader) with their own meson and CMake as
  host tools under an xmake task, rather than explicit source lists.
- **G-b.** Defer the LLVM port (llvmpipe, lavapipe) until a gate needs a
  guest CPU Vulkan.
- **G-c.** Deferred with 马良 (2026-12-18). If it reopens, MALIANG.md's
  recommendation is a Mesa Gallium frontend, carried as an out-of-tree patch
  queue.
- **G-d.** Mesa on the big-endian profiles is best effort, gated and
  recorded. While 马良 is deferred, okgui's software canvas is their
  guaranteed graphics path.

The kernel-side decisions (the Xe route, xe versus i915, the QEMU rebuild,
the bare-metal lane, the firmware package, the display node major) are at
the top of the kernel's GPU.md.
