# Mali Termux WSI

Window System Integration (XCB, Wayland, Win32, headless) for Mali GPUs on Termux (Termux:X11).

## License

This project is licensed under the MIT License — see the [LICENSE](LICENSE) file for details.

## Overview

A zero-copy Window System Integration (WSI) layer that lets desktop Linux
applications (X11, KDE, Minecraft, Firefox) run on Android’s proprietary
ARM Mali GPU, **without Android root** and **without Mesa/Zink**.

Note for Proot users: If you are running in a proot (glibc) environment and want to test the loaders before my native glibc shim is ready, you can use [SaicharanKandukuri/proot-sphal](https://github.com/SaicharanKandukuri/proot-sphal). It uses the loaders from this project and works in glibc environments.

### Local device

| | |
|--|--|
| **Hardware** | Xiaomi 24040RN64Y (MediaTek) |
| **GPU** | Mali-G52 MC2 |
| **CPU** | MediaTek Helio G91 Ultra (MT6769G) |
| **OS** | Android 14 (stock, no root, locked bootloader) |
| **Environment** | Termux (Bionic linker, no proot) |

### Local device (Security)

| Property | Value |
| :--- | :--- |
| **Verified boot state** | Green (AVB 1.2) |
| **dm-verity** | Enforcing |
| **Bootloader** | Locked |
| **Root access** | None |

The entire stack runs entirely in userspace on a stock, locked device. 
No root, no custom kernel, no modifications to the system partition.

### Also tested on

| GPU | Testers (Discord) |
|-----|-------------------|
| Mali-G72, Mali-G78 | @saicharankandukuri (Zman) |
| Mali-G72 | @nonameforidea |
| Mali-G77 MC9 | @bullymaguire0024 (BullyMaguire) |

### Requirements

To run this WSI shim and achieve hardware acceleration, your device and environment must meet the following minimum conditions:

- **GPU:** ARM Mali-G52 or Mali-G78 and newer (Bifrost / Valhall architectures).
  Note: Older drivers or GPUs (e.g., Mali-G72) might work, but may lack certain hardware features or extensions.
- **CPU Architecture:** AArch64 (ARM64). The assembly trampolines are written exclusively for this architecture.
- **Android OS:** Android 10 (API 29) or newer.
  Note: Required by the build (`clang` enforces a minimum of API 29 and blocks API 28), and aligns with `AHardwareBuffer` (AHB) zero-copy support and native dma-buf sharing. Older Android versions (such as Android 9) are best-effort depending on driver/VNDK support.
- **Graphics APIs:**

| API | Requirement |
| :--- | :--- |
| EGL | 1.4 or 1.5. |
| OpenGL ES | OpenGL ES 3.2 (required for zero-copy paths and compute shaders). |
| Vulkan | Vulkan 1.1 or newer (required for the Vulkan WSI path). |

- **Environment:** Termux (including `proot` / `chroot` setups as needed) with an X11/XCB server (e.g., Termux:X11) or a Wayland compositor (e.g., Weston, Sway).
  Note: Native Android/Termux runs against Bionic, while `proot` or `chroot` environments typically use glibc—be mindful of ABI/library boundaries and `LD_LIBRARY_PATH` / `LD_PRELOAD` matching when bridging between Bionic and glibc.

## Contents

- [Overview](#overview)
- [Building](#building)
- [Notes](#notes)
- [Vulkan](#vulkan)
- [OpenGL](#opengl)
- [WGL](#wgl)
- [GLFW](#glfw)
- [GLU](#glu)
- [GLUT](#glut)
- [GBM](#gbm)
- [GLES](#gles)
- [EGL](#egl)
- [DRM](#drm)
- [OpenCL](#opencl)
- [OpenVG](#openvg)
- [DirectX](#directx)
- [VA-API driver](#va-api-driver)
- [Roadmap](#roadmap)
- [Notes from Arm engineers](#notes-from-arm-engineers)
- [Third-party code](#third-party-code)
- [Architecture](#architecture)

| Library | Path | Output | Summary |
|---|---|---|---|
| Vulkan | `API/Vulkan` | `libvulkan.so.1` | Mali driver loader plus XCB, Wayland, Headless WSI (Windows apps via Wine/Hangover) |
| OpenGL | `API/GL` | `libGL.so.1` | GLX 1.4 over EGL, desktop GL 1.x–4.6 emulated on GLES, SPIR-V via SPIRV-Cross |
| GLFW | `API/GL/GLFW` | `libglfw.so.3` | GLFW 3.6 on xcb + EGL |
| GLU | `API/GL/GLU` | `libGLU.so.1` | GLU 1.3, self-contained |
| GLUT | `API/GL/GLUT` | `libglut.so.3` | Small GLUT on Xlib + GLX |
| WGL | `API/GL/WGL` | part of `libGL.so.1` | WGL over the GLX/EGL shim: pixel formats, contexts, swap (for Windows apps, work in progress) |
| GBM | `API/EGL/GBM` | `libgbm.so.1` | GBM over AHardwareBuffer |
| DRM | `API/drm` | `libdrm.so.2` | Kernel-less DRM/KMS emulation |
| VA-API | `API/dri` | `ahb_drv_video.so` | Video decode via AMediaCodec |
| GLES | `API/GLES` | `libGLESv2.so.2` | GLES 1.x/2.0/3.x over the Mali blob, zero-copy AHB + DRI3 |
| EGL | `API/EGL` | `libEGL.so.1` | EGL over the Mali blob: X11, XCB, Wayland, GBM, surfaceless; zero-copy AHB + DRI3 / linux-dmabuf |
| OpenCL | `API/CL` | `libOpenCL.so` | Trampolines to the Mali OpenCL driver, no ICD loader |
| OpenVG | `API/VG` | `libOpenVG.so.1` | OpenVG 1.1 subset over GLES 3.0: paths, strokes, gradients, VGU |
| DirectX | `API/DirectX` | `libd3dc10.so` | D3D10 device over GLES 3.1/3.2 with a flat C API: DXBC via vkd3d-shader + SPIRV-Cross, BCn via ASTC; early `dxgi.dll` / `d3d10.dll` for Hangover |

Repository layout:

    API/Vulkan/        Vulkan loader, WSI, and shims
    API/GL/            Desktop OpenGL, GLX, and EGL shims
    API/GLES/          GLES 1.x/2.x/3.x shim (zero-copy WSI)
    API/EGL/           EGL shim (X11/XCB/Wayland/GBM platforms)
    API/GL/GLFW/       Custom GLFW 3.6 implementation
    API/GL/GLU/        Custom GLU 1.3 implementation
    API/GL/GLUT/       Custom GLUT implementation
    API/GL/WGL/        WGL layer, compiled into libGL.so.1
    API/EGL/GBM/       GBM over AHardwareBuffer
    API/CL/  OpenCL shim (trampolines to the Mali driver)
    API/VG/            OpenVG + VGU shim over GLES 3.0
    API/DirectX/       D3D10 device over GLES (libd3dc10.so) + Wine DLLs (Wine/)
    API/drm/           Kernel-less DRM/KMS emulation
    API/dri/           VA-API driver (MediaCodec backend)
    src/               Bundled third-party code (libtess2, GLFW headers, bcdec, OpenVG headers)
    makefile           Build orchestration

## Notes

When using X11 with `-glamor` (`termux-x11 ... -glamor`), run GL/GLES apps with `SHIM_AHB_SOCKET=1 SHIM_PRESENT_COPY=0`

## Building

    make               # build everything into build/
    make vulkan        # or: glfw, glu, glut, gles, gles1, drm, dri, egl, gl, cl, vg, vginfo, d3d
    make clean

Run an application against the freshly built libraries:

    LD_LIBRARY_PATH=$PWD/build ./your_app

Each library section below lists its own dependencies and options.

## Vulkan

Path: `API/Vulkan`

A drop-in replacement for `libvulkan.so.1`. It loads the Mali driver through
the Android HAL (SPHAL) and adds a WSI layer on top (XCB, Wayland and
headless surfaces, swapchain, DRI3/Present, linux-dmabuf).
adds a WSI layer on top (XCB, Wayland, Win32 and headless surfaces,
swapchain, DRI3/Present, linux-dmabuf).

### Layout

- `Scripts/libvulkan.c` – aarch64 stubs and jump table
- `Include/mali_loader.h` – Mali HAL/driver loader
- `Include/vulkan_wsi_x11.h` – WSI (XCB, Wayland, Win32, headless), swapchain, layer chain
- `Include/shim_dl.h` – dlopen indirection (bionic or libhybris for glibc)
- `Include/vulkan_calls.inc` – list of Vulkan functions (generated)
- `Include/vk_desktop_texture.h`, `Include/vk_desktop_texture_c.h`, `Scripts/vkdt_impl.cpp` – BCn emulation (compute shaders)
- `Include/vk_astc_glsl.h` – ASTC 4x4 encoder shaders used by the BCn transcoder
- `Extensions/Scripts/` – emulated extensions and device features
- `build/wayland/linux-dmabuf-*` – client protocol code, generated by
  `wayland-scanner` during the build (not checked in)

### Dependencies

    pkg install clang make libxcb vulkan-headers libglvnd-dev libwayland libwayland-protocols

`make bcshaders` also needs `glslc` (`pkg install shaderc`).

`wayland-scanner` is installed by `libwayland` and must be in `PATH` (it
generates the linux-dmabuf client code). `libwayland-protocols` supplies the
protocol XML files under `$PREFIX/share/wayland-protocols`. `libglvnd-dev`
supplies the EGL/GL/GLES headers. `libx11` is only needed for `XLIB=1`.

### Build

    make vulkan            # build/libvulkan.so.1
    make vulkan XLIB=1     # with Xlib surface support
    make vulkan GLIBC=1    # glibc guest (libhybris)
    make bcshaders         # BCn emulation shaders, into build/vk/shaders/

`make clean` removes the shaders, so run `make bcshaders` again after it.

The Wayland protocol files are generated automatically before the library
is compiled. The generated `linux-dmabuf-protocol.c` is compiled into
`libvulkan.so.1` itself (its interfaces are private to the library).

### Usage

    LD_LIBRARY_PATH=$PWD/build vulkaninfo --summary
    LD_LIBRARY_PATH=$PWD/build vkcube --wsi xcb
    LD_LIBRARY_PATH=$PWD/build vkcube --wsi wayland

### Environment variables

| Variable | Effect |
|---|---|
| `MALI_ICD_LIB` | Path to the Mali driver (default `/vendor/lib64/egl/libGLES_mali.so`) |
| `VULKAN_DEBUG=1` | Verbose logging (`VULKAN_LAYER_DEBUG` is an alias) |
| `VULKAN_CPU=1` | Force CPU copy mode (MIT-SHM / `wl_shm`). Always on for Win32 |
| `VULKAN_NOVSYNC=1` | ... XCB: present with `ASYNC`. Wayland: no frame-callback throttle. Win32: skip `DwmFlush` |
| `VULKAN_SYNC=1` | XCB only: synchronous zero-copy (no presentation thread) |
| `VULKAN_NOSHM=1` | XCB only: disable MIT-SHM for CPU copy |
| `VULKAN_DMABUF=1\|name` | Zero-copy via dma-buf heap, without AHB |
| `VULKAN_AHB_LINEAR=vendor3\|none` | AHB allocation usage flags |
| `VULKAN_HEADLESS_DUMP=dir` | Headless only: write every presented frame to `dir/frame_NNNNNN.ppm` |
| `VK_LAYER_PATH`, `VK_INSTANCE_LAYERS` | Layer search path / layers to enable |
| `VK_SHIM_TRACE=1` | Call trace and SIGSEGV diagnostics handler |
| `VKDT_DISABLE=1` | Turn BCn emulation off |
| `VKDT_ASTC=0` | Decode BCn to RGBA8 / RGBA16F instead of transcoding to ASTC 4x4 |
| `VKDT_SHADER_DIR=dir` | Directory with the BCn emulation SPIR-V files |

### How it works

**1. Stub library.** `libvulkan.c` exports every Vulkan entry point listed
in `vulkan_calls.inc`. Each one is a tiny aarch64 stub that loads a pointer
from a jump table (`g_tab[index]`) and branches to it. Only the scratch
registers x16/x17 are used, so arguments pass through untouched and the
stubs work for any function signature. If a slot is empty, the stub calls
`shim_unresolved`, which prints the missing function name and returns
`VK_ERROR_EXTENSION_NOT_PRESENT`.

**2. Loading the Mali driver.** A constructor runs at load time:

- The vendor driver (`MALI_ICD_LIB`) is opened from the `sphal` linker
  namespace (`android_dlopen_ext`, with `android_load_sphal_library` as a
  fallback). In a glibc guest, libhybris' `hybris_dlopen` is used instead.
- The `HMI` symbol is read and the `hwvulkan` device `vk0` is opened.
- `vkGetInstanceProcAddr` is found by probing slots 17-19 of the HAL device
  and checking via `/proc/self/maps` that the pointers lie inside the
  driver's executable mapping.

**3. Filling the jump table.** Global functions are resolved at startup.
After `vkCreateInstance` the table is refilled with instance-level
pointers, and after `vkCreateDevice` with device-level ones. Both lookups
go through the WSI layer first, so its functions override the driver's.

**4. WSI layer (`vulkan_wsi_x11.h`).** The Mali HAL has no window-system
support, so this layer provides it. Every surface has a kind
(`WSI_XCB`, `WSI_WAYLAND`, `WSI_HEADLESS`) and the swapchain code branches
on it.
support, so this layer provides it. Every surface has a kind
(`WSI_XCB`, `WSI_WAYLAND`, `WSI_WIN32`, `WSI_HEADLESS`) and the swapchain
code branches on it.

- Surfaces: `VK_KHR_surface`, `VK_KHR_xcb_surface` (optionally
  `VK_KHR_xlib_surface`), `VK_KHR_wayland_surface`, `VK_KHR_win32_surface`,
  `VK_EXT_headless_surface`. `VK_KHR_android_surface` is advertised too, but
  it is a stub: it creates a headless surface and ignores the window pointer.
- Swapchain: `VK_KHR_swapchain`, `swapchain_maintenance1`, mutable format.
- These extensions are advertised to the application but removed from the
  create info before it reaches the driver.
- Extra device extensions needed for zero-copy (AHB, dma-buf, external
  semaphore/memory fd) are enabled automatically when supported.
- Requested features the GPU does not support are disabled instead of
  failing device creation.
- The API version is capped at Vulkan 1.1.

**5. Presentation paths.** The swapchain tries zero-copy first and falls
back to CPU copy. What "present" means depends on the surface kind.

*XCB*

1. **Zero-copy, async (default).** Images are backed by an
   `AHardwareBuffer` (or a dma-buf heap with `VULKAN_DMABUF`). The buffer
   fd is wrapped into an X pixmap with DRI3 `PixmapFromBuffer` and the same
   memory is imported into Vulkan. On present, a sync_fd is exported from a
   semaphore; a worker thread waits on it and calls `xcb_present_pixmap`.
   For FIFO the worker waits for `PresentCompleteNotify` (vsync gating,
   disabled automatically if no event arrives within 250 ms).
2. **Zero-copy, sync** (`VULKAN_SYNC=1`). Waits on a fence in
   `vkQueuePresentKHR`, then `xcb_copy_area`.
3. **CPU copy** (`VULKAN_CPU=1`, or fallback if zero-copy fails). The image
   is copied to a host-visible buffer and sent with MIT-SHM (fd passing,
   SHM 1.2+) or `xcb_put_image` in chunks that fit the X request size.

*Wayland*

The layer never touches the application's default event queue. It uses its
own `wl_event_queue`, proxy wrappers for the display and the surface, and
dispatches only that queue (from acquire and present, with the usual
`prepare_read` protocol). There is no worker thread: presentation is
synchronous.

1. **Zero-copy** (linux-dmabuf). Same AHB / dma-buf heap memory as on XCB,
   wrapped into a `wl_buffer` with `zwp_linux_buffer_params_v1.create_immed`
   (format `XRGB8888`). Used only if the compositor advertises
   `XRGB8888` with the linear (or implicit) modifier, otherwise the layer
   falls back to `wl_shm`. `vkQueuePresentKHR` waits on a fence, then
   attaches, damages and commits.
2. **CPU copy** (`VULKAN_CPU=1` or fallback). The image is copied to a
   host-visible buffer, then memcpy'd into a `wl_shm` pool (one buffer per
   image) and committed.

Buffer reuse is driven by `wl_buffer.release`: `vkAcquireNextImageKHR`
only returns images the compositor has released.

*Headless*

No window system. Images are plain device-local images. With
`VULKAN_HEADLESS_DUMP` set, the CPU-copy path is used and each frame is
written as a PPM file; without it, present only waits for the wait
semaphores and signals the present fence.

*Win32*

CPU copy only (zero-copy needs AHB, DRI3 or linux-dmabuf, none of which
exist on Windows). Presentation is synchronous: `vkQueuePresentKHR` submits
the copy command buffer, waits on a fence (5 s timeout), then blits the
host-visible buffer to the window with `SetDIBitsToDevice`. The DIB is a
top-down 32-bit `BI_RGB` bitmap, which matches the BGRA swapchain memory,
so no swizzle is needed.

*Windows applications (Wine / Hangover)*

Nothing special is needed in the WSI layer. Wine's `winevulkan` turns a
Win32 surface into an XCB surface on the host and calls this library, so the
XCB path above is used (zero-copy async by default). Tested with Hangover 11.16
(FEX `libarm64ecfex.dll`) running `vkcubepp.exe`:

  VULKAN_DEBUG=1 wine vkcube.exe
  starting FEX (Hangover 11.16) based libarm64ecfex.dll
  0154:fixme:process:NtSetInformationProcess (0xffffffffffffffff,0x000007d0,0x7d83a3cf48,0x00000004) stub
  0154:fixme:process:NtSetInformationProcess (0xffffffffffffffff,0x000007d1,0x7d83a3cf48,0x00000008) stub
  Selected WSI platform: win32
  vulkan_debug: entering wsi_CreateInstance...
  Selected GPU 0: Mali-G52 MC2, type: IntegratedGpu, apiVersion: 4198577 (1.1.177), driverVersion: 134221824 (32.1.0)
  vulkan_debug: mode ZERO-COPY async (AHB + DRI3), 3 images 500x500
  vulkan_debug: vsync gating (present mode 2) = 1


`Selected WSI platform: win32` in that log is printed by the application,
not by this library.
Also tested: `wine vulkaninfoSDK.exe --summary` reports Vulkan 1.1.177 on
Mali-G52 MC2 (DRIVER_ID_ARM_PROPRIETARY). The instance extension list shown
under Wine is Wine's own (it exposes `VK_KHR_win32_surface`, not the XCB or
Wayland ones).

**6. Present modes.**

- XCB: FIFO is vsynced. MAILBOX drops older queued frames and keeps the
  newest. IMMEDIATE (or `VULKAN_NOVSYNC=1`) presents with the Present
  `ASYNC` option.
- Wayland: FIFO throttles on `wl_surface.frame` (waits at most 100 ms, so a
  hidden window cannot stall the application). MAILBOX and IMMEDIATE commit
  without waiting for a frame callback; they are limited only by the number
  of free buffers.
- Headless: all modes return immediately.
- Win32: FIFO calls `DwmFlush()` after the blit. MAILBOX and IMMEDIATE (or
  `VULKAN_NOVSYNC=1`) return without waiting.
  
**7. Resize.**

- XCB: the window geometry is polled; when it differs from the swapchain
  size, `vkAcquireNextImageKHR` returns `VK_ERROR_OUT_OF_DATE_KHR` and
  `vkQueuePresentKHR` returns `VK_SUBOPTIMAL_KHR`, so the application
  recreates the swapchain.
- Wayland and headless: `currentExtent` is `0xFFFFFFFF` (the swapchain
  chooses the size), so the application is responsible for recreating the
  swapchain when its window changes size.

**8. Layers.** Layers (`libVkLayer*.so` / `libvk*.so`) are loaded from
`VK_LAYER_PATH` and chained using the loader-layer interface, with the
driver as the last link.

### Extensions added by the shim

| Extension | Notes |
|---|---|
| `VK_EXT_physical_device_drm` | Reports the `libdrm` shim nodes (by default `card0` 226:0, `renderD128` 226:128). Listed only if that `libdrm.so` is found |
| `VK_KHR_get_display_properties2` | `*2` queries for the emulated display |
| `VK_EXT_direct_mode_display`, `VK_EXT_acquire_drm_display` | One `VkDisplayKHR`, mapped to the first DRM connector. Acquire does not take exclusive ownership |
| `VK_KHR_synchronization2` | Emulated on Vulkan 1.1 if the driver lacks it (`Extensions/Scripts/vk_synchronization2.h`) |
| `VK_KHR_dynamic_rendering` | Emulated with render passes and framebuffers if the driver lacks it (`Extensions/Scripts/vk_dynamic_rendering.h`) |
| `VK_KHR_maintenance4` | Emulated if the driver lacks it (`Extensions/Scripts/vk_maintenance4.h`), `maxBufferSize` is reported as 1 GiB. Not tested yet; `VK_EMU_MAINT4=0` turns it off |
| `VK_EXT_depth_clip_enable` | Advertised only, if the driver lacks it: depth clipping stays on even when the app disables it. `VK_EMU_DEPTHCLIP=0` turns it off |

Set `VK_EMU_SYNC2=0` or `VK_EMU_DYNRENDER=0` to turn an emulation off.

Emulation limits:

- `synchronization2`: `ATTACHMENT_OPTIMAL` and `READ_ONLY_OPTIMAL` are translated
  in barriers and dynamic rendering attachments, not in render passes or
  descriptors.
- `dynamic_rendering`: no depth/stencil resolve; suspend/resume becomes
  separate render passes.
- Emulated functions call the driver directly, so Vulkan layers do not see them.
- Graphics pipelines, MSAA and secondary command buffers with the emulated
  dynamic rendering are not covered by tests yet.

### Emulated device features

Each one is used only if the driver lacks the feature.

| Feature | How | Switch |
|---|---|---|
| `fillModeNonSolid` | A generated geometry shader draws the edges or corners (`Extensions/Scripts/vk_fill_mode_non_solid.h`) | On by default, `VK_EMU_FILL=0` turns it off |
| `logicOp` (partial) | Fixed-function blending (`Extensions/Scripts/vk_logicop.h`) | Off by default, `VK_EMU_LOGICOP=1` turns it on |
| `shaderClipDistance` | SPIR-V rewrite: distances become varyings, the fragment shader discards (`Extensions/Scripts/vk_clip_distance.h`) | On by default, `VK_EMU_CLIP=0` turns it off |
| `dualSrcBlend` (partial) | SPIR-V rewrite, two draws when one is not enough (`Extensions/Scripts/vk_dual_src_blend.h`) | Off by default, `VK_EMU_DUALSRC=1` turns it on |
| `textureCompressionBC` | Compute shaders, see [BCn textures](#bcn-textures) | On when the shaders exist, `VKDT_DISABLE=1` turns it off |

`shaderClipDistance` limits:

- Pipelines with geometry or tessellation shaders, pipeline libraries, shader
  objects and inline shader modules (`maintenance5`) are not emulated.
- Emulated wireframe pipelines (`fillModeNonSolid`) are not clipped.
- Fragment shader writes to buffers or images still happen for clipped pixels.
- `VK_EMU_CLIP_DUMP=prefix` writes `prefix.vert.spv` and `prefix.frag.spv`,
  for `spirv-val`.

`fillModeNonSolid` limits:

- Pipelines with their own geometry or tessellation shader are drawn filled.
- Face culling does not apply to the emulated lines and points.
- Flat varyings may take another vertex's value.
- `VK_EMU_FILL_DUMP=file` writes the last generated shader, for `spirv-val`.

`logicOp` limits:

- Supported on UNORM attachments: `CLEAR`, `AND`, `AND_REVERSE`, `COPY`,
  `AND_INVERTED`, `NO_OP`, `XOR`, `OR`.
- Exact only when source and destination channels are 0 or 1.
- The other operations and integer formats are drawn as `COPY`, with a message.
- Float and sRGB attachments ignore `logicOp`, as the Vulkan specification says.

None of the `fillModeNonSolid`, `logicOp` and `shaderClipDistance` emulations
has been tested with a rendering test yet.

### BCn textures

BC images are created in a format that Mali can sample, and
`vkCmdCopyBufferToImage` runs a compute shader on the blocks.

| App format | ASTC (default) | With `VKDT_ASTC=0` or without ASTC |
|---|---|---|
| BC1–BC5, BC7 (UNORM / sRGB) | ASTC 4x4 LDR | RGBA8 |
| BC6H | ASTC 4x4 HDR (needs ASTC HDR) | RGBA16F |

With ASTC, one shader decodes the BC block and encodes the ASTC block into a
buffer, which is then copied to the image. The `*_astc.spv` files must all
exist, otherwise the RGBA path is used.

Limitations:

- The ASTC path has not been compiled or run on a device yet.
- Recompressing to ASTC loses quality, most visibly on BC5 normal maps.
- BC1 and BC4 take twice their original size in ASTC (8 instead of 4 bits per texel).
- `vkCmdCopyImageToBuffer` is not supported on images transcoded to ASTC.
- Negative BC6H (signed) values are clamped to 0 in the ASTC path.
- BC4 / BC5 SNORM, 3D images and linear tiling are not supported.

### Limitations

- AArch64 only.
- One instance and one device per process.
- Wayland presentation is synchronous (the CPU waits for the GPU fence on
  every frame); there is no explicit-sync / async path yet.
- Wayland zero-copy with AHB uses optimal tiling. If the image looks
  corrupted, the buffer may be compressed (AFBC) while the compositor reads
  it as linear; use `VULKAN_DMABUF=1` or `VULKAN_CPU=1`.
- Wayland: present from a single thread per surface.
- Win32: CPU copy only, so the frame goes GPU → host buffer → GDI. Expect
  much lower performance than the XCB zero-copy path at high resolutions.
  Present is synchronous and `vkGetPhysicalDeviceWin32PresentationSupportKHR`
  returns true for every graphics queue family.
- Win32: layers (`VK_LAYER_PATH`, `VK_INSTANCE_LAYERS`) are ignored.
- Win32: link with `user32`, `gdi32` and `dwmapi`.
- The native `WSI_WIN32` code in `vulkan_wsi_x11.h` (CPU copy, GDI blit) is
  only compiled for Windows builds and is not used under Wine (Native Termux with Termux:X11).

## OpenGL

Path: `API/GL`

A `libGL.so.1` that provides GLX 1.4 on top of the EGL shim and emulates
desktop OpenGL (1.x up to 4.6 core and 3.2 compat) over the GLES that Mali offers.
It also exports all `gl*` functions (it embeds `libGLESv2_shim.c`).
SPIR-V shaders (`GL_ARB_gl_spirv`, core in 4.6) are converted to GLSL ES with
SPIRV-Cross.

### Layout

- `Scripts/glx_shim.c` – GLX API, contexts, drawables; the main C translation
  unit, it `#include`s all the other `.c` files
- `Scripts/gl_compat.c` – GL 1.x over GLES 1.1: `glBegin/glEnd`, display
  lists, `glRasterPos`/`glDrawPixels`/`glBitmap`
- `Scripts/gl_es_emul.c` – version/extension strings, GLSL → GLSL ES
  translation, S3TC/RGTC/BPTC upload handling (GPU decode with CPU fallback),
  1D textures, misc. missing calls
- `Scripts/gl_spirv.c` – `GL_ARB_gl_spirv`: `glShaderBinary` (SPIR-V format)
  and `glSpecializeShader`, SPIR-V → GLSL ES 3.20 through the SPIRV-Cross C API
- `Scripts/gl_dsa.c` – `ARB_direct_state_access` (GL 4.5): `glCreate*`,
  `glNamed*`, `glTexture*`, `glVertexArray*` ... as bind → call → restore over
  ES 3.2, plus `glGetQueryBufferObject*`
- `Scripts/gl_gl46.c` – the rest of GL 4.5/4.6 that is not DSA:
  `glMultiDraw{Arrays,Elements}IndirectCount`, `glPolygonOffsetClamp`,
  `glTextureBarrier`, `glGetTextureSubImage`, `glGetnTexImage`,
  `glGetnUniformdv`, and the `glBindBuffer` wrapper that tracks
  `GL_PARAMETER_BUFFER`
- `Scripts/gl_dt_bridge.cpp` – C++ bridge to `Include/gl_desktop_texture.h`:
  compute-shader decoding of BC1/BC2/BC3/BC6H/BC7 for compressed texture
  uploads, and `dtb_astc_to_bc` (ASTC → BCn, experimental). Compiled
  separately and linked into `libGL.so.1`
- `Include/gl_desktop_texture.h` – single-header GPU encoder/decoder for
  BC1–BC7 (BC6H included); also usable standalone
- `Include/gl_astc_desktop.h` – ASTC → BC1–BC7/BC6H on the GPU (experimental):
  hardware ASTC decode, then the encoder from `gl_desktop_texture.h`
- `Scripts/gl_es_alias.c`, `Include/gl_alias.h` – ARB/EXT/OES/KHR aliases, DSA wrappers
- `Scripts/gl_desktop_ext.c` – `glPolygonMode`, multi-draw, BGRA/BGR→RGBA/RGB
  upload conversion for `glTexImage2D`/`glTexSubImage2D`
- `Scripts/gl_dsb.c` – dual-source blending via `GL_ARM_shader_framebuffer_fetch`
- `Scripts/gl_clipdist.c` – `gl_ClipDistance` emulation
- `Scripts/gl_litfix.c` – int→float literal repair for GLSL ES
- `Scripts/gl_drawlog.c`, `gl_atlasdump.c` – debugging tools
- `Include/glx_autoes.h` – picks the ES version from the app's imports
- `Scripts/gl_tex1d.c` – obsolete (superseded by `gl_es_emul.c`), not built

### Dependencies

    pkg install clang make libxcb libx11 libglvnd spirv-cross

Also needs `src/bcdec` (bundled, CPU decoder), `API/GLES/Include/gles_list.h`
and the EGL shim at runtime. The GPU BC decoder needs a C++17 compiler
(`clang++`) and `libc++`. `libX11` and `libX11-xcb` are loaded with `dlopen`.

SPIRV-Cross must provide its C API (`spirv_cross/spirv_cross_c.h`) and either
the static archives (`libspirv-cross-*.a`) or `libspirv-cross-c-shared.so`.
It is linked into `libGL.so.1` and its symbols are not exported.

### Build

    make gl                # build/libGL.so.1 (+ libGL/libGLX/libOpenGL aliases)

SPIRV-Cross is linked statically by default (`SPV_LIBS` in the makefile). To
link the shared library instead:

    make gl SPV_LIBS=-lspirv-cross-c-shared

### Usage

    LD_LIBRARY_PATH=$PWD/build ./your_app

### ES version selection

| Source (in priority order) | Result |
|---|---|
| `GLX_ES=1\|2\|3` | forced |
| `GLX_GL` (e.g. `21`, `33`, `46`) | `<20` → ES1, `>=30` → ES3 |
| `glXCreateContextAttribsARB` | ES profile; major 1 → ES1; major 2 → ES2 (EGL shim upgrades to ES3); major ≥3 → ES3; explicit major ≥2 with robust/reset skips the ES1 heuristics (fixes Qt/KWin share contexts) |
| Imported symbols of the app | fixed-function only → ES1 (legacy/no-version contexts), shaders → ES2/3 |
| Fallback | ES2 (`GLX_DEFAULT_ES=3` for ES3) |

Fixed-function applications run on ES1; shader applications on ES3, with
the reported version up to GL 4.6.

### Environment variables

| Variable | Effect |
|---|---|
| `GLX_ES`, `GLX_GL`, `GLX_DEFAULT_ES` | ES version / reported GL version (see above) |
| `GLX_ARGB_VISUAL=0x..` | Override the auto-detected 32-bit ARGB visual id |
| `GLX_FORCE_DEPTH24` | Disable the ARGB variants (debug only) |
| `GLX_LORIE_AHB` | TFP zero-copy via Lorie's private DRI3 AHB export: unset or `0` = disabled (default, stock server), `1` = enable (patched server only) |
| `GLX_TFP_RAW=0` | Disable native `GL_BGRA_EXT` staging upload; always convert to RGBA |
| `GLX_TFP_DAMAGE=0` | Disable XDamage-based partial CPU TFP updates (full readback each frame) |
| `GLX_TFP_STATS=1` | Print per-second CPU TFP fetch/upload/pre-draw statistics |
| `GLX_HIDE_EXT="A,B"` | Hide extensions from the application |
| `GLX_NO_GPU_BC=1` | Disable GPU BC decoding, use the CPU decoder (bcdec) for all formats |
| `GLX_NO_LITFIX=1` | Disable the int→float literal repair |
| `GL_DEBUG=1` | Verbose logging (`MALI_DEBUG`, `EGL_DEBUG` also work); shows `GPU BC decode: on/off`, and every 5 s the `GLX_EXT_texture_from_pixmap` bind statistics (binds, sub/full uploads, MB, average ms) |
| `vblank_mode=0` | Mesa-compatible: start windows with swap interval 0 (no vsync, tearing possible). The application can still change it with `glXSwapInterval*` |
| `GLX_DEBUG=1` | Log the auto ES detection |
| `GLX_TRACE=1` | Log `glGetIntegerv`/`glGetStringi` queries on stdout |
| `GLX_SHADER_DUMP=1` | Print shaders sent to Mali (also the GLSL ES generated from SPIR-V) |
| `GLX_DUMP_TEXT=1` | Save WebRender text shaders to `$TMPDIR` |
| `GLX_DSB_DEBUG=1`, `GLX_DSB_TEST=1..5` | Dual-source blending debug / test modes |
| `GLX_DRAWLOG=<n>\|text\|swap\|fb0` | Log unique draw-state signatures |
| `GLX_SWAPDUMP=x,y,w,h`, `GLX_SWAPDUMP_CH=r\|g\|b` | ASCII dump of the framebuffer at swaps 6/20/60 |
| `GLX_ATLAS_DUMP=<n>`, `GLX_ATLAS_TEX`, `GLX_ATLAS_WH` | ASCII dump of uploaded atlas glyphs |
| `GLX_ERRLOG=1` | Log GL errors in texture uploads |
| `GLX_FS_TEST`, `GLX_FS_DBG` | Fragment shader debug injection (WebRender text) |

### How it works

- **Contexts:** GLX contexts map to EGL ES contexts; drawables are windows
  (EGL window surfaces), pbuffers, or pixmaps (pbuffer + `xcb_put_image`
  on flush/swap).
- **Fixed function:** `glBegin/glEnd` become client-side vertex arrays
  (QUADS → triangles); display lists record and replay commands; `glDrawPixels`
  and `glBitmap` are drawn with textured/solid quads.
- **GLSL:** GLSL 1.10–4.40 is translated to GLSL ES 1.00 / 3.20; `sampler1D`,
  `sampler2DRect`, `sampler1DArray`, `gl_ClipDistance` and dual-source
  outputs are rewritten. Shaders that fail on int→float conversions are
  recompiled with promoted literals.
- **SPIR-V (`GL_ARB_gl_spirv`):** `glShaderBinary` with
  `GL_SHADER_BINARY_FORMAT_SPIR_V` stores the module; `glSpecializeShader`
  converts it to GLSL ES 3.20 with SPIRV-Cross (separate textures and samplers
  are combined, descriptor sets are stripped, specialization constants are
  applied) and compiles it on Mali. The stage comes from the shader object.
  Other binary formats go to the driver. If the conversion fails the shader
  simply fails to compile and the reason is printed on stderr.
- **GL 4.5 / 4.6:** `ARB_direct_state_access` is emulated by binding the
  object, calling the ES function and restoring the binding; texture targets
  are tracked from `glCreateTextures` and `glBindTexture`.
  `glMultiDraw*IndirectCount` reads the count from the parameter buffer on the
  CPU and loops over `glDraw*Indirect`; `GL_PARAMETER_BUFFER` is tracked by the
  shim because ES cannot bind it.
- **Textures:** uploads of BC1 with alpha, BC2, BC3 (S3TC) and BC6H, BC7
  (BPTC) are decoded on the GPU by compute shaders (ES 3.1+ contexts):
  the blocks go to an SSBO, are decoded into a temporary RGBA8 / SRGB8_A8 /
  RGBA16F texture and copied into the application's texture with
  `glCopyImageSubData`. The destination's `MIN_FILTER` is relaxed during the
  copy, so textures that are still incomplete (only level 0 defined) work.
  Everything else uses the CPU decoder (bcdec) and uploads uncompressed
  data: BC1 RGB (opaque, `0x83F0` / `0x8C4C`), RGTC (BC4/BC5), non-array
  cubemaps, allocations without data, and any GPU failure. ETC/EAC pass
  through; `TEXTURE_1D` uses a height-1 2D texture.
- **Desktop texture upload conversions:** Mali's GLES backend rejects
  `GL_BGRA`/`GL_BGR` uploads into ordinary fixed-point textures and enforces
  the narrower ES format/type/internalformat table even for `NULL` uploads.
  `glTexImage2D`, `glTexSubImage2D` and `glTexSubImage3D` (including texture
  arrays) convert those uploads to RGBA/RGB in software, honor unpack
  alignment, row length, skip rows/pixels, image height/skip images and PBO
  offsets, expand packed 32-bit `GL_UNSIGNED_INT_8_8_8_8`/`_REV` pixels to
  canonical bytes, and normalize desktop color combinations to ES-valid ones:
  component selection/dropping/expansion (`RGBA`↔`RGB`, `RGB`→`RGBA` with
  alpha 1, `RGBA`→`R8`/`RG8` etc.), `R8`/16-bit fixed-point type conversion,
  and `GL_BGRA_EXT`/`GL_BGR_EXT` internal formats to ordinary RGBA8/RGB8
  storage. Depth and depth-stencil uploads are normalized to ES3's matching
  type (`DEPTH_COMPONENT16`/`UNSIGNED_SHORT`, `DEPTH_COMPONENT24`/`UNSIGNED_INT`,
  `DEPTH_COMPONENT32F`/`FLOAT`, `DEPTH24_STENCIL8`/`UNSIGNED_INT_24_8`),
  converting desktop float/byte/short/float-32-24-8 sources and mapping
  unsized `GL_DEPTH_COMPONENT`/`GL_DEPTH_STENCIL` internal formats.
- **Multiple same-stage shaders:** desktop apps may attach several shader
  objects of one stage to a program (ES forbids this). `glLinkProgram`
  combines each same-stage group's declarations/definitions, deduplicating
  identical text and preferring declarations with layout qualifiers or
  initializers, compiles one temporary shader and restores the
  application-visible attachments after linking. Uniform initializers are
  stripped before ES compilation and applied as link-time defaults (and as
  program-uniform values on link for `glGetUniform*`/`glProgramUniform*`
  queries before first use); scalars, vectors, signed/unsigned vectors,
  bools, matrices and fixed-size arrays are supported with basic constant
  expressions.
- **GLVND aliases:** `libGL.so`, `libGLX.so`, `libGLX.so.0`, `libOpenGL.so`
  and `libOpenGL.so.0` are symlinks to the single `libGL.so.1` (for every
  ABI), not copies. Processes that load both `libGLX.so.0` and
  `libOpenGL.so.0` then share one GLX config/context table; separate copies
  each keep private GLX state and can make `glXGetVisualFromFBConfig` fail
  in the library copy that did not create the configs.
- **Queries:** `GL_VERSION`, extensions and many limits are spoofed;
  `GLX_MESA_query_renderer` is probed from the driver.
- **ASTC:** `GL_COMPRESSED_*_ASTC_*` uploads are not touched by the shim; the
  Mali driver decodes them natively. `gl_astc_desktop.h` is only for
  converting ASTC blocks to BCn (cache, export, apps that accept only BC7):
  the blocks are uploaded to a hardware ASTC texture, a compute shader samples
  it with `texelFetch` into a temporary RGBA8 (RGBA16F for BC6H) image, and the
  BCn encoder writes the result. sRGB ASTC is converted back to sRGB so the BCn
  blocks hold the same encoded values. `dtb_astc_to_bc` saves and restores the
  GL state it touches (program, texture unit 0, SSBO 0, image unit 0, pixel
  unpack buffer).

### Limitations

- Needs an ES context underneath; fixed-function calls require ES1
  (use `GLX_ES=1` if auto-detection fails).
- Not recorded in display lists: `glDrawPixels`, `glBitmap`, vertex arrays.
- No pixel transfer (scale/bias/map), no `GL_UNPACK_ROW_LENGTH` on ES1.
- `glXUseXFont`, `glClampColor`, secondary color, fog coord, double
  attributes and conditional render are stubs. `glProvokingVertex` emulates
  `GL_FIRST_VERTEX_CONVENTION` for triangles/strips/fans and lines by
  rotating/expanding indices at draw time (Mali ES uses the last vertex).
  `GL_DEPTH_CLAMP` is emulated in the vertex shader for emulated desktop GL
  contexts (not combined with clip-distance shaders). `glReadPixels`/`glGetTexImage`
  convert desktop color formats/types (including `_INTEGER`) and read depth,
  stencil and depth-stencil attachments through shader/stencil bit-plane
  passes with Z24S8 packing; 24-bit fixed-point depth readback may differ by
  one least-significant bit due to float sampling.
- Clip distances are always applied (ignores `glEnable(GL_CLIP_DISTANCEn)`).
- `glPolygonMode` LINE/POINT only for triangles in emulated ES2/3 contexts.
- GPU BC decoding: BC6H textures end up as RGBA16F (not RGB16F), and the
  GPU path creates a temporary texture and buffer per upload. The 2D upload
  path is covered by tests; sub-image, 3D/array and PBO uploads use the same
  code but are less tested. Use `GLX_NO_GPU_BC=1` to compare with the CPU path.
- SPIR-V: specialization constants are passed as raw 32-bit values, no
  SPIR-V extensions are reported (`GL_NUM_SPIR_V_EXTENSIONS` is 0), and
  features that GLSL ES 3.20 lacks (for example `double`) cannot be converted.
- GL 4.5/4.6 gaps: `glPolygonOffsetClamp` ignores the clamp value; indirect
  draws need `baseInstance` = 0 in the commands (an ES limit); 
  `glGetTextureSubImage` only reads RGBA with `UNSIGNED_BYTE` or `FLOAT`;
  `glGetCompressedTexImage`, `glGetCompressedTextureImage` and
  `glGetCompressedTextureSubImage` do nothing (ES cannot read back compressed
  data); `glTextureBarrier` is a memory barrier; the `GL_QUERY_BUFFER` binding
  is not emulated.
- Advertised only: `GL_ARB_cull_distance`, `GL_ARB_derivative_control`,
  `GL_ARB_shader_group_vote`, `GL_ARB_shader_atomic_counter_ops`,
  `GL_ARB_pipeline_statistics_query`, `GL_ARB_transform_feedback_overflow_query`,
  `GL_ARB_conditional_render_inverted` and `GL_KHR_no_error` are listed so that
  GL 4.5/4.6 feature checks (for example `glewinfo`) pass, but they have no
  real implementation. Hide them with `GLX_HIDE_EXT` if an application
  misbehaves.
- Do not load this together with `libGLESv2.so.2` in the same process.
- `GLX_EXT_texture_from_pixmap`: `glXBindTexImageEXT` first attempts the
  shim's `EGL_KHR_image_pixmap` / DRI3 `BuffersFromPixmap` zero-copy import.
  Lorie's private DRI3 AHB export is disabled by default because stock
  Termux:X11 does not implement that request and rejects it without consuming
  the transferred fd, which would desynchronise the X connection's fd stream;
  set `GLX_LORIE_AHB=1` only with a patched server that supports it. Otherwise
  the shim falls back to reading the X pixmap. The CPU readback
  uses MIT-SHM (`xcb_shm_get_image` into a per-pixmap memfd) when the server
  supports it, copies the packed rows into a persistent staging buffer, and
  uploads standard little-endian 24/32-bit BGRX/BGRA pixmap data directly as
  `GL_BGRA_EXT` storage instead of converting every pixel to RGBA on the CPU
  (`GLX_TFP_RAW=0` forces the generic RGBA conversion path; non-standard
  masks, byte orders or non-32bpp formats also use that path). Without
  MIT-SHM it falls back to `xcb_get_image`. The generic readback honors
  the server image byte order, the pixmap depth's xcb format (bits per pixel /
  scanline padding) and the visual's RGB masks (and alpha mask for depth 32),
  with a fast path for the common little-endian 24/32-bit RGB layout.
  `GLX_TEXTURE_2D_EXT`,
  `GLX_TEXTURE_RECTANGLE_EXT` and `GLX_MIPMAP_TEXTURE_EXT` are supported
  (mipmaps are regenerated after upload; rectangle textures use the shader
  target translation). Multiple textures may bind the same pixmap without an
  intervening release; release detaches all bound textures in the current
  context, defers remaining cross-context detaches until that context next
  draws, and destroys the shared EGLImage when the last binding is gone.
  Deleting a bound texture or re-specifying it with `glTexImage2D` releases
  the color-buffer binding. CPU readback uses the X Damage extension on a
  private XCB connection: unchanged frames skip readback/upload, damaged
  frames queue the damage bounding boxes for all damaged pixmaps in the frame
  and then read them (batched MIT-SHM transfer when available), uploading
  only the changed rectangles via `glTexSubImage2D`; `GLX_TFP_DAMAGE=0`
  disables this and falls back to a full readback per frame. `GLX_TFP_RAW=0`
  disables the native BGRA staging upload and uses the generic RGBA
  conversion; `GLX_TFP_STATS=1` prints per-second fetch/upload/pre-draw
  statistics to stderr. `GLX_FRONT_LEFT_EXT` only
  (no `GLX_FRONT_RIGHT/BACK/AUX` buffers); spec GLX error injection for
  invalid create/bind/release/query requests is still not provided (invalid
  calls return quietly rather than raising X protocol errors).
- GLX pixmaps are EGL pbuffers copied back to the X pixmap with `xcb_put_image`
  on `glFlush`/`glFinish`/`glXWaitGL`/`glXSwapBuffers`/context switch.
  This is slow for large pixmaps and not suited to per-frame use.
- `GLX_EXT_buffer_age` reports the real EGL surface age: 0 before the first
  presented frame and after a resize/recreation, and 1 thereafter on the
  zero-copy dmabuf path because the persistent application FBO preserves the
  previous frame. The legacy fallback waits until a frame is presented and
  reports 0. Querying a drawable that is not current leaves the age at 0
  instead of raising `GLXBadDrawable`, because WSI cannot inject X protocol
  errors from these void entry points.
- `GLX_NV_delay_before_swap` is estimated, not tied to a real vblank. The swap
  period starts when the previous `glXSwapBuffers` on the window returned and
  lasts `swap_interval / refresh rate` (override with `GLX_REFRESH_HZ`).
  `glXDelayBeforeSwapNV` returns False without waiting before the first swap,
  with swap interval 0, for non-window drawables, and for invalid arguments (no
  X errors are raised).
- `GLX_MESA_pixmap_colormap`: `glXCreateGLXPixmapMESA` behaves like
  `glXCreateGLXPixmap`. The colormap is ignored because only TrueColor visuals
  are supported; `PseudoColor`, `StaticColor`, `GrayScale` and `StaticGray`
  visuals are rejected.
- `GLX_OML_swap_method`: every GLXFBConfig reports `GLX_SWAP_METHOD_OML` as
  `GLX_SWAP_UNDEFINED_OML`, because EGL does not guarantee exchange or copy
  semantics for the back buffer. `glXChooseFBConfig` matches the attribute
  exactly: `GLX_SWAP_EXCHANGE_OML` and `GLX_SWAP_COPY_OML` return no configs,
  while `GLX_SWAP_UNDEFINED_OML` and `GLX_DONT_CARE` do not filter.
- `GLX_EXT_swap_control` is per-drawable: its interval is stored per GLX
  window/surface and applied when that drawable is made current or swapped.
  `GLX_MAX_SWAP_INTERVAL_EXT` is 1; larger intervals are clamped to 1.
  Interval 0 selects the async/mailbox present path in the EGL shim.
  `GLX_EXT_swap_control_tear` is not advertised, so a negative interval is
  rejected and `GLX_LATE_SWAPS_TEAR_EXT` is 0.
- `GLX_SGIX_fbconfig` entry points are aliases of the GLX 1.3 ones.
  `GLX_ARB_create_context_no_error` and `GLX_ARB_context_flush_control` are
  advertised only; their attributes are ignored. `GLX_CONTEXT_DEBUG_BIT_ARB`
  and `GLX_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB` are accepted and validated
  (and passed to EGL); the ES-backed EGL shim cannot toggle a native desktop
  debug/forward-compatible context flag, and the exported GL 3.3 core
  emulation has no deprecated compatibility profile to disable.
- Each EGL config is exposed through separate GLXFBConfig wrappers for the
  root 24-bit visual and, for alpha-capable configs, the 32-bit ARGB visual
  detected from the X server. `GLX_VISUAL_ID`, `glXGetVisualFromFBConfig`,
  `glXChooseVisual` and `glXCreateWindow` use each wrapper's visual, and
  `glXChooseFBConfig` sorts matches using the GLX 1.4 precedence rules.
  `GLX_FBCONFIG_ID` is unique per wrapper. `GLX_DRAWABLE_TYPE` is derived
  from the EGL config's surface type (window/pbuffer/pixmap; TFP adds pixmap
  support to window configs). `GLX_ARGB_VISUAL` can override the detected
  ARGB visual id and `GLX_FORCE_DEPTH24` disables the ARGB variants for
  debugging. `GLX_ARGB_VISUAL`/`GLX_FORCE_DEPTH24` are no longer required
  for KWin/Qt mixed depth-24/depth-32 operation. `glXWaitX` synchronizes the
  application's Xlib connection with `XSync`; `glXCopyContext` and
  `glXSelectEvent` remain no-ops. `glXQueryDrawable` reports
  `GLX_WIDTH`, `GLX_HEIGHT`, `GLX_FBCONFIG_ID`, `GLX_PRESERVED_CONTENTS`,
  `GLX_LARGEST_PBUFFER`, the swap interval attributes and TFP texture
  attributes. `glXQueryContext` implements `GLX_FBCONFIG_ID`,
  `GLX_RENDER_TYPE`, `GLX_SCREEN` and the profile mask. The GL build also
  creates `libOpenGL.so`/`libOpenGL.so.0` and `libGL`/`libGLX`/`libGLX.so.0`
  aliases for GLVND-based Qt/KWin, all as symlinks to the same `libGL.so.1`
  so every load shares one GLX config table.
- Mailbox / no-vsync presenting (`SHIM_MAILBOX=1`, or swap interval 0 with
  `EGL_SWAP_TEARING_HINT_VSYNC_EXT`) does not limit the frame rate by itself.
  Paced X11 presentation keeps at most one `PresentPixmap` in flight and uses
  `PresentIdleNotify`/vblank completion to release the next frame; mailbox
  then drops older queued frames and presents only the newest (skipped slots
  are fenced before return). The application still keeps rendering and each
  accepted frame costs a GPU blit and a fence wait; if no present buffer is
  free the swap is dropped. The FPS shown by the application counts
  `glXSwapBuffers` calls, including dropped frames, so it can be much higher
  than what reaches the screen. Use `SHIM_STATS=1` to see app/presented/shown,
  dropped and skipped counts. Cap the frame rate in the application, or keep
  vsync on, for anything heavy. Swap interval 0 without mailbox presents
  asynchronously and can tear.
- If a swap or fence wait takes longer than `SHIM_STALL_MS` (default 250 ms),
  the shim forces vsync on that surface to recover, so a very slow frame can
  silently turn a no-vsync setup back into a vsynced one.
- Running without vsync can overload the whole device, not just the
  application. Mailbox mode (`SHIM_MAILBOX=1`) with glmark2 at 1920x1080 and
  the default sync mode froze the Termux:X11 UI until the process was
  stopped with Ctrl+C. At 800x600 it only caused some stutter. With
  `SHIM_SYNC=implicit` the same 1920x1080 test showed some stutter but the UI
  stayed stable, so the sync mode matters as well as the resolution. The
  exact bottleneck (GPU, X server or compositor) was not identified, and
  other devices or drivers may behave differently.
  The shim bounds the number of frames in flight (`SHIM_BUFFERS`, 4 by default,
  8 at most), but the bound is not absolute: if the server stops sending
  `IDLE_NOTIFY` events, the shim stops waiting after 300 ms and presents
  without waiting for free buffers. Keep vsync on for heavy or untested
  applications, especially at high resolutions, try `SHIM_SYNC=implicit` if
  no-vsync freezes the UI, and check the real presented/dropped rates with
  `SHIM_STATS=1`. If the UI freezes, stop the application from a terminal
  (Ctrl+C or `kill`).
- ASTC: the Mali driver supports ASTC LDR for all 14 2D footprints (RGBA and
  SRGB8_ALPHA8), plus the OES 3D footprints. HDR ASTC support depends on the
  GPU generation; check `GL_KHR_texture_compression_astc_hdr` in the extension
  string at runtime.
- Power-of-two limits: Mali reports GL_MAX_TEXTURE_SIZE = 16383 (not 16384). Apps like Blender assume a power-of-two atlas; rows after 16383 are misplaced and text/icons break. The shim rounds GL_MAX_TEXTURE_SIZE, GL_MAX_3D_TEXTURE_SIZE, GL_MAX_CUBE_MAP_TEXTURE_SIZE, GL_MAX_RENDERBUFFER_SIZE down to a power of two in glGetIntegerv (16383 → 8192).
  
## WGL

Path: `API/GL/WGL`

A WGL layer for Windows OpenGL applications. It is not a separate library:
`wgl_shim.c` is `#include`d at the end of `glx_shim.c`, so `libGL.so.1`
exports the `wgl*` functions next to `glX*`. It reuses the GLX shim's EGL
display, config and context code, so Windows applications get the same desktop
GL emulation (compat 2.1 / core up to 4.6) as native GLX ones.

### Layout

- `Scripts/wgl_shim.c` – pixel formats, contexts, swap, extension strings
- `wglinfo.c` (test tool) – `glxinfo`-style work-alike, self-contained
  (no `windows.h`, no GLEW)

### Exported functions

| Group | Functions |
|---|---|
| Pixel format | `ChoosePixelFormat`, `SetPixelFormat`, `GetPixelFormat`, `DescribePixelFormat` |
| Contexts | `wglCreateContext`, `wglCreateLayerContext`, `wglDeleteContext`, `wglShareLists`, `wglMakeCurrent`, `wglGetCurrentContext`, `wglGetCurrentDC` |
| Swap | `SwapBuffers`, `wglSwapBuffers`, `wglSwapLayerBuffers` |
| Extensions | `wglGetProcAddress`, `wglGetExtensionsStringARB/EXT`, `wglCreateContextAttribsARB`, `wglChoosePixelFormatARB`, `wglGetPixelFormatAttribivARB`, `wglMakeContextCurrentARB`, `wglGetCurrentReadDCARB`, `wglSwapIntervalEXT`, `wglGetSwapIntervalEXT` |
| Stubs | `wglUseFontBitmapsA/W` (return FALSE) |

Advertised extensions: `WGL_ARB_extensions_string`, `WGL_EXT_extensions_string`,
`WGL_ARB_pixel_format`, `WGL_ARB_make_current_read`, `WGL_ARB_create_context`,
`WGL_ARB_create_context_profile`, `WGL_EXT_create_context_es_profile`,
`WGL_EXT_create_context_es2_profile`, `WGL_EXT_swap_control`.

### Build

No extra target: `make gl` builds `build/libGL.so.1` with the WGL functions.

### Environment variables

| Variable | Effect |
|---|---|
| `WGL_DEBUG=1` | Log format enumeration, context creation and EGL errors (`GL_DEBUG`, `EGL_DEBUG` also enable it) |
| `WGL_MSAA=1` | Also expose multisampled formats (see limitations) |
| `WGL_ALLFMT=1` | Also expose RGB565 formats |
| `GLX_ES`, `GLX_GL`, `GLX_DEFAULT_ES` | ES version / reported GL version, same as for GLX |
| `GLX_ARGB_VISUAL`, `GLX_FORCE_DEPTH24` | Same as for GLX |

### How it works

- **Pixel formats:** built at startup from the EGL configs that have
  `EGL_WINDOW_BIT` and ES2. Duplicates are removed and the list is sorted so
  that format 1 is RGBA8 + D24S8, then RGBA8 + D24, RGBA8, RGB8 variants.
  `ChoosePixelFormat` and `wglChoosePixelFormatARB` pick by penalty score
  (color, alpha, depth, stencil). The format set with `SetPixelFormat` is
  remembered per DC and its config is used for the context.
- **Contexts:** created lazily, so `wglShareLists` still works before the first
  `wglMakeCurrent`. A legacy `wglCreateContext` reports GL 2.1 compatibility
  (over ES 3.x); `wglCreateContextAttribsARB` honours major/minor/profile/flags,
  and an ES profile (`0x4`) creates a native ES context. The context struct
  starts with a `glx_ctx`, so the GLX emulation code (`gl_compat.c`,
  `gl_es_emul.c`) sees it like any other context.
- **GL API:** the context is created with `EGL_OPENGL_API`, which the EGL shim
  maps to OpenGL ES. Which ES version sits underneath is decided by
  `glx_es_version` (see [ES version selection](#es-version-selection)).
- **Drawables:** an `HDC` is turned into an X11 window id by the weak function
  `wgl_dc_to_window(HDC)`. The default returns the `HDC` itself, which is
  right for native tests such as `wglinfo` (HDC = XID). A host such as Wine
  must provide a real implementation (HDC → HWND → X11 client window).
- **Swap:** `SwapBuffers` and `wglSwapBuffers` call `glXSwapBuffers` on the
  window, so the zero-copy present path of the EGL shim is used.

### Limitations

- `SwapBuffers` is a gdi32 function on Windows. Whatever loads this library
  must route it here (replacement `opengl32.dll`, hook, or a patched driver).
- The wiring to Wine / Hangover is not done yet: `wgl_dc_to_window` needs a
  host implementation, and the Windows calling convention (`WINE_ABI`) has
  only been compiled, not tested.
- No MSAA: the EGL shim renders window surfaces into its own non-multisampled
  FBO and ignores the config's sample count. Multisampled formats are hidden
  unless `WGL_MSAA=1`, and selecting one does not give real antialiasing.
- RGB565 formats are hidden by default.
- `wglShareLists` only works before the destination context is first made
  current (EGL cannot add sharing later).
- A context keeps the config of the DC it was first made current on.
- No pbuffers (`WGL_ARB_pbuffer`), no `WGL_ARB_render_texture`, no
  `WGL_ARB_multisample`, no float/sRGB pixel formats.
- `wglUseFontBitmaps*`, `wglCopyContext`, `wglUseFontOutlines*`, layer planes
  and overlays are stubs or missing.
- `wglinfo` shows `0` for the `bf` and `ms` columns because
  `PIXELFORMATDESCRIPTOR` has no such fields; use
  `wglGetPixelFormatAttribivARB` for the real values.
- Same GL limitations as the [OpenGL](#opengl) section.
  
## GLFW

Path: `API/GL/GLFW`

A custom GLFW 3.6 implementation for Termux:X11 on Mali GPUs. It uses pure
xcb (no Xlib), xkbcommon for keyboard input and EGL for contexts.

### Layout

- `Scripts/libglfw.c` – the whole library in one file
- `src/glfw/include/` (repo root) – original GLFW 3.6 headers

### Dependencies

    pkg install clang make libxcb libxkbcommon libglvnd-dev vulkan-headers

The Termux GLFW package (older version) is not used: its header lacks
constants this build needs, so the headers are bundled in `src/glfw`.

### Build

    make glfw              # build/libglfw.so.3

### Environment variables

| Variable | Effect |
|---|---|
| `GLFW_SCALE=<float>` | Content scale reported to applications (default 1.0) |
| `GLFW_DEBUG=1` | Log X errors |

### How it works

- **Window and input:** xcb windows, EWMH/ICCCM properties for title, size
  hints, fullscreen, maximize and iconify. Key codes are evdev codes
  (X keycode - 8) mapped to `GLFW_KEY_*`; text comes from xkbcommon
  (xkbcommon-x11 when available, default keymap otherwise).
- **Contexts:** EGL only. `GLFW_OPENGL_ES_API` gives ES 1/2/3.
  `GLFW_OPENGL_API` binds the desktop API, which the EGL shim maps to ES.
  The display comes from `eglGetPlatformDisplay(EGL_PLATFORM_XCB_EXT)`.
- **Events:** `glfwWaitEvents` polls the xcb socket plus an internal pipe, so
  `glfwPostEmptyEvent` can wake it from other threads.
- **Cursor:** hidden, disabled (virtual cursor with pointer warp and grab)
  and captured modes; standard cursor shapes from the X cursor font.
- **Clipboard:** UTF-8 selection owner and requestor.
- **Monitors:** RandR outputs and modes, with a single-screen fallback.
- **Vulkan:** the loader is opened at runtime; surfaces use
  `VK_KHR_surface` and `VK_KHR_xcb_surface`.

### Limitations

- Joysticks and gamepads, gamma ramps, custom cursors, drag and drop,
  raw mouse motion and mouse passthrough are stubs that return the proper
  GLFW error.
- Only the X11 platform is available.
- Framebuffer size equals window size (no HiDPI scaling).

## GLU

Path: `API/GL/GLU`

A self-contained implementation of GLU 1.3 for Termux. It has no X11 or
Mali-specific code and only needs an OpenGL library underneath.

### Layout

- `Scripts/glu.c` – matrices, quadrics, mipmaps, image scaling, error strings
- `Scripts/glu_nurbs.c` – NURBS curves and surfaces
- `Scripts/glu_tess.c` – polygon tessellator (wrapper over libtess2)
- `src/libtess2/` (repo root) – bundled copy of libtess2, not available in Termux

### Dependencies

    pkg install clang make libglu

`libglu` is only needed for the headers (`GL/gl.h`, `GL/glu.h`).

### Build

    make glu               # build/libGLU.so.1

### How it works

- **Projection and camera:** `gluPerspective`, `gluLookAt`, `gluProject`,
  `gluUnProject` etc. are computed on the CPU and applied through
  `glMultMatrixd`, so they work with any compatibility-profile GL.
- **Quadrics:** spheres, cylinders and disks are emitted as triangle strips,
  lines or points with `glBegin`/`glEnd`, with optional normals and texture
  coordinates.
- **Images and mipmaps:** only `GL_UNSIGNED_BYTE` is supported. Scaling uses
  a box filter when shrinking and linear interpolation when enlarging.
  1D/2D/3D mipmaps are uploaded level by level (3D uses
  `glXGetProcAddressARB("glTexImage3D")`).
- **NURBS:** B-spline evaluation on a sampled grid. In renderer mode it draws
  directly with GL; in tessellator mode it calls the user callbacks.
- **Tessellation:** contours are collected, passed to libtess2, and the
  result is returned through the usual `GLU_TESS_*` callbacks as
  `GL_TRIANGLES` (or `GL_LINE_LOOP` with `GLU_TESS_BOUNDARY_ONLY`).

### Limitations

- NURBS trimming (`gluBeginTrim`, `gluPwlCurve`) is not implemented.
- NURBS sampling is parametric, not pixel-based, so `gluLoadSamplingMatrices`
  has no effect.
- The tessellator ignores `GLU_TESS_EDGE_FLAG` and always outputs triangles.
- Image functions accept only `GL_UNSIGNED_BYTE`.

## GLUT

Path: `API/GL/GLUT`

A small GLUT implementation ("mglut") on top of Xlib and GLX. It runs on
any X server (Termux:X11) with a GLX-capable `libGL`.

### Layout

- `Scripts/mglut.c` – window, GLX context, event loop, timers, input
- `Scripts/mglut_shapes.c` – solid/wire cube, sphere, cone, torus, polyhedra
- `Scripts/mglut_font.c` – bitmap fonts (`glutBitmapCharacter`, ...)
- `Scripts/mglut_stubs.c` – unimplemented API (menus, overlays, ...)
- `Include/mglut_fontdata.h` – generated glyph data

### Dependencies

    pkg install clang make freeglut libx11

`freeglut` is only needed for the header (`GL/glut.h`).

### Build

    make glut              # build/libglut.so.3

### How it works

- **Window:** `glutCreateWindow` picks a GLX visual, trying progressively
  weaker attributes (no stencil/accum, then no alpha, then minimal depth).
- **Main loop:** pending X events are dispatched to the callbacks, then
  timers, then the idle function, then the display callback. When there is
  nothing to do it sleeps in `select()` until the next event or timer.
- **Input:** key repeat can be filtered, special keys are translated to
  `GLUT_KEY_*`, wheel buttons produce a down/up pair like FreeGLUT.
- **Shapes:** generated with `glBegin`/`glEnd`; polyhedra are built at
  runtime with outward-facing normals.
- **Fonts:** 7 bitmap fonts rendered with `glBitmap` from embedded data.

### Limitations

- One window only; sub-windows are not supported.
- Menus, overlays, color index, stroke fonts, spaceball, tablet, joystick
  and video resize are stubs and do nothing.
- Game mode is a plain fullscreen window.
- Teapot, `glutSolidCylinder` and `glutBitmapString` are not implemented.

## OpenCL

Path: `API/CL`

A `libOpenCL.so` that exposes the Mali driver's OpenCL implementation to
regular Linux applications (clinfo, pyopencl, ffmpeg, ...) without an ICD
loader. Nothing is translated: every `cl*` call is forwarded to the vendor
driver.

### Layout

- `Scripts/libOpenCL_shim.c` – trampolines and driver loader
- `build/cl/` – generated at build time (not checked in): `cl_list.h`
  (exported functions), `cl.map` (symbol version script), `gen_cl_exports.sh`

### Dependencies

    pkg install clang make binutils

`binutils` provides `nm`, used to scan the Mali library. `clinfo` is only
needed for testing.

### Build

    make cl                # build/libOpenCL.so (+ libOpenCL.so.1 copy)

The list of exported functions is generated by running `nm -D` on the
Mali driver, so the library must be built on the target device. To use
another driver path:

    make cl MALI_CL_LIB=/vendor/lib64/libOpenCL.so

### Usage

    LD_LIBRARY_PATH=$PWD/build clinfo

### How it works

- **Trampolines:** every `cl*` function found in the driver becomes a tiny
  aarch64 stub that loads a pointer from a table and branches to it
  (only x16 is used, so any signature works).
- **Loading:** a constructor opens the Mali driver through SPHAL and fills
  the table with `dlsym`.
- **Versioning:** the version script groups symbols as `OPENCL_1.0` ...
  `OPENCL_3.0`, as applications linked against the official loader
  expect. Only symbols the driver actually has are exported.
- **Soname:** `libOpenCL.so` (without `.1`). Bionic matches the `verneed`
  entry of Termux binaries against the soname, so `.so.1` is not found.

### Limitations

- AArch64 only.
- No ICD loader: `clIcdGetPlatformIDsKHR` and `OCL_ICD_VENDORS` are not
  involved, only the Mali platform is visible.
- Supported OpenCL version and extensions are whatever the driver reports.

## OpenVG

Path: `API/VG`

An OpenVG 1.1 implementation (`libOpenVG.so.1`, VGU included) on top of
GLES 3.0. Every `vg*` call is translated to GL: paths are flattened on the
CPU, filled through libtess2 and stroked as triangles, paint and image
drawing run in a fragment shader, and masks live in an R8 texture. It runs
on whatever GLES library is loaded, including the `libGLESv2.so.2` and
`libEGL.so.1` built by this repository.

### Layout

- `Scripts/libOpenVG_shim.c` – context, state, paint, paths, flattening,
  fill and stroke; it includes the files below (one translation unit)
- `Scripts/vg_images.inc` – images, pixel transfer, pattern paint
- `Scripts/vg_mask.inc` – masking and mask layers
- `Scripts/vg_filters.inc` – image filters
- `Scripts/vg_pathops.inc` – path length, point along path, transform,
  interpolate, bounds
- `Scripts/vg_glyphs.inc` – fonts and glyphs
- `Scripts/vg_ext.inc` – Khronos extensions (EGL image, iterative average blur,
  the advanced-blending program)
- `Scripts/vg_parametric.inc` – `VG_KHR_parametric_filter` (`vgParametricFilterKHR`)
- `Scripts/vg_gpufilter.inc` – GLSL ES 3.0 versions of some filters (see Filters)
- `Scripts/libvgu_shim.c` – VGU (shapes and warp matrices) and the `vgu*KHR`
  helpers of `VG_KHR_parametric_filter`
- `include/VG/` – Khronos headers (`openvg.h`, `vgu.h`, `vgext.h`, `vgplatform.h`)
  and `vgshim.h` with the shim-specific calls
- `Tools/vginfo.c` – reporting tool (not part of the library)
- `Tools/vgtest.c` – headless EGL self-test suite (not part of the library)
- `src/libtess2/` (repo root) – bundled libtess2, shared with GLU

### Dependencies

    pkg install clang make

The EGL and GLES 3 headers come from the toolchain, as for the GLES and
EGL libraries. libtess2 is bundled.

### Build

    make vg                # build/libOpenVG.so.1 (+ libOpenVG.so copy)
    make vginfo            # bin/vginfo
    make vgtest            # bin/vgtest
    make vg VG_VERSION_STR=0.2.0

`libOpenVG.so.1` links against `libGLESv2` and `libEGL` in `build/`. `vginfo`
and `vgtest` are built into `bin/` with `-rpath` pointing to `../build`. The
makefile stops with an error if `API/VG/Scripts/` has no sources. If a
shader fails to compile or link, the shim prints the driver log to stderr.

### Usage

The shim does not create a surface. The application creates an EGL
context (GLES 3.0) and makes it current, then initialises the library:

    #include <VG/openvg.h>
    #include <VG/vgshim.h>

    vgCreateContextSH(width, height);   /* once, with the context current */
    /* ... vg* calls ... */
    vgResizeSurfaceSH(w, h);            /* after the surface is resized */
    vgDestroyContextSH();

Link with `-lOpenVG`. `vginfo` prints the OpenVG and EGL info:

    ./bin/vginfo           # info
    ./bin/vginfo -q        # quiet exit check

`vgtest` runs a headless self-test (EGL pbuffer): fill, stroke with caps,
dashes, linear and radial gradients, images, pattern paint, masking, alpha
blending, path queries, an image filter, glyphs and the extensions (advanced
blending, iterative blur, parametric filter with the VGU helpers, EGL sync,
EGL image) and compares every GPU filter with the CPU one (`VG_FILTER_CPU=1`)
under three format and channel-mask settings:

    ./bin/vgtest

The exit code is 0 on success and 2 if a test fails.

Every test line ends with its time in ms and the run ends with the total.
`./bin/vgtest -b` adds a benchmark of the 11 filter cases on a 256x256 image:
ms and fps per call on the GPU path and on the CPU path (`VG_FILTER_CPU=1`),
and the ratio between them.

### Strings and version

| Query | Value |
|---|---|
| `VG_VENDOR` | `GL_VENDOR` of the current context (EGL vendor if GL returns none) |
| `VG_RENDERER` | `GL_RENDERER` of the current context |
| `VG_VERSION` | `1.1` |
| `VG_EXTENSIONS` | `VG_KHR_EGL_image VG_KHR_iterative_average_blur VG_KHR_advanced_blending VG_KHR_parametric_filter`, plus `VG_KHR_EGL_sync` when the driver has `EGL_KHR_fence_sync` and `GL_OES_EGL_sync` |

The shim's own version is `vgShimVersionSH()` (default `0.1.0`, set with
`VG_VERSION_STR`). `VG_VENDOR` and `VG_RENDERER` are read once, in `vgCreateContextSH`;
`VG_EXTENSIONS` is built on every call, because `VG_KHR_EGL_sync` depends on
what the driver reports for the current context.

### How it works

- **Handles:** every object (`VGPath`, `VGPaint`, `VGImage`, `VGMaskLayer`,
  `VGFont`) is 32-bit in `openvg.h`, so objects are kept in a handle table
  and the application only sees indices. An invalid handle raises
  `VG_BAD_HANDLE_ERROR`.
- **Matrices:** five 3x3 matrices, selected through `VG_MATRIX_MODE`. The
  path, image and glyph matrices go to the vertex shader (the image matrix
  may be projective, so `vguComputeWarp*` results work); the two paint
  matrices are inverted on the CPU and map surface geometry to paint
  space. The other matrices are forced to affine.
- **Paths:** segments and coordinates are stored as floats (`scale` and
  `bias` are applied when data is appended, for all four datatypes).
  Flattening handles every segment type: absolute and relative, `H`/`V`,
  smooth quads and cubics, and the four arc types (converted from the
  endpoint form). Curve and arc subdivision depends on the matrix scale
  (about 0.1 px tolerance).
- **Fill:** contours go to libtess2 with the current fill rule and are
  drawn as indexed triangles.
- **Stroke:** the stroke geometry is built in user space (segments, joins,
  caps) and transformed by the path matrix, so non-uniform scales deform
  the pen as the specification requires. Joins: miter (with miter limit),
  round, bevel. Caps: butt, round, square. Zero-length subpaths get round
  and square caps.
- **Dashing:** applied after flattening, with phase and
  `VG_STROKE_DASH_PHASE_RESET`. An odd trailing dash entry is ignored.
- **No double blending:** if the surface has a stencil buffer, each stroke
  is drawn through a stencil test so overlapping pieces blend once.
  Without stencil bits, translucent strokes can darken where pieces
  overlap.
- **Alpha:** the shader outputs premultiplied colour, so the drawing
  surface holds premultiplied alpha (what EGL window surfaces expect).
  `vgReadPixels` and `vgGetPixels` convert back to straight alpha.
- **Blend modes:** `SRC`, `SRC_OVER`, `DST_OVER`, `SRC_IN`, `DST_IN`,
  `SCREEN`, `ADDITIVE` and the Porter-Duff modes of `VG_KHR_advanced_blending`
  (`CLEAR`, `DST`, `SRC_OUT`, `DST_OUT`, `SRC_ATOP`, `DST_ATOP`, `XOR`) map to
  GL blend functions. `MULTIPLY`, `DARKEN`, `LIGHTEN` and the other modes of
  that extension need the destination colour and run in a second shader
  program (see Extensions).
- **Paint:** solid colour, linear and radial gradients, with pad, repeat
  and reflect spread, premultiplied ramps, a focal point (clamped inside
  the circle) and up to 16 stops. Missing end stops are added and invalid
  stops are dropped, as the specification describes. Pattern paint samples
  an image with fill, pad, repeat or reflect tiling.
- **Images:** RGBA8 textures holding straight alpha; child images share
  the parent's texture. Supported formats: the 8888 family (RGBX, RGBA,
  RGBA premultiplied, in RGBA, ARGB, BGRA and ABGR orders), 565, 5551,
  4444, L_8 and A_8, for both the "s" and "l" variants. Reads and writes
  clip to the image. `VG_IMAGE_MODE` normal and multiply are supported.
- **Pixel operations:** `vgSetPixels`, `vgWritePixels` and `vgCopyPixels`
  draw without blending or masking; scissoring applies.
- **Masking:** an R8 texture the size of the surface, multiplied into
  every draw while `VG_MASKING` is on. `vgMask`, `vgRenderToMask` (path
  coverage is rendered to a second texture and combined) and mask layers
  support all six operations. The mask is reset when the surface is
  resized.
- **Filters:** `vgColorMatrix`, `vgConvolve`, `vgSeparableConvolve`,
  `vgGaussianBlur`, `vgLookup` and `vgLookupSingle` have a CPU version in
  floating point, honouring `VG_FILTER_CHANNEL_MASK`,
  `VG_FILTER_FORMAT_PREMULTIPLIED` and the four tiling modes. It is the
  reference and reports every error.
- **GPU filters:** `vgColorMatrix`, `vgGaussianBlur`,
  `vgIterativeAverageBlurKHR` and `vgParametricFilterKHR` first try a
  GLSL ES 3.0 version (`vg_gpufilter.inc`): one full-screen triangle per
  pass, the source read with `texelFetch`, tiling done in the shader, the
  channel mask as `glColorMask`. Blurs are separable passes (kernel in an
  `R32F` texture) through two `RGBA16F` textures, so no precision is lost
  between passes. The CPU version is used when `VG_FILTER_CPU=1` is set,
  when an argument is wrong (so the error is reported as before), when
  `dst` and `src` (or the blur image) share a texture, when the destination
  texture cannot be rendered to (an EGL image, for example), when a
  multi-pass blur finds no `RGBA16F` render target, and for
  `PF_LITERAL_SPEC=1`. `vgConvolve`, `vgSeparableConvolve`, `vgLookup` and
  `vgLookupSingle` are still CPU only.
- **Parametric filter:** `vgParametricFilterKHR` combines the source image, a
  blurred copy (only its alpha is used), a highlight and a shadow paint (solid
  colour, or the colour ramp of a linear gradient), two offsets and the
  `VG_PF_*_KHR` flags into glow, drop shadow and bevel effects in one call. It
  works in premultiplied float (GPU first, CPU as fallback, see GPU filters)
  and honours `VG_FILTER_CHANNEL_MASK`.
  The `vgu*KHR` helpers create the blur with `vgIterativeAverageBlurKHR`
  (`VG_TILE_PAD`, all channels written whatever the channel mask is) and then
  call it.
- **Glyphs:** path glyphs are copied from the path, image glyphs from the
  image. Drawing uses the glyph matrix and `VG_GLYPH_ORIGIN`, and advances
  the origin by the escapement.
- **Path operations:** `vgPathLength` and `vgPointAlongPath` measure the
  flattened path; `vgTransformPath` turns every segment into an absolute
  one (arcs become cubics) and applies the path matrix;
  `vgInterpolatePath` replaces the destination path.
- **Scissoring:** `VG_SCISSORING` and `VG_SCISSOR_RECTS` (up to 32
  rectangles) are applied with one pass per rectangle. `vgClear` and the
  image calls follow them.
- **GL state:** drawing uses the shim's own VAO, program and buffers. The
  previous VAO and active texture unit are restored; the current program,
  the array and element buffer bindings and the textures bound to units 0
  to 2 are not. Blending, the scissor test and (for strokes) the stencil
  test are enabled as needed.

### Supported API

| Area | Calls |
|---|---|
| Context | `vgCreateContextSH`, `vgDestroyContextSH`, `vgResizeSurfaceSH`, `vgGetError`, `vgGetString`, `vgHardwareQuery`, `vgFlush`, `vgFinish`, `vgClear` |
| State | `vgSet{i,f,iv,fv}`, `vgGet{i,f,iv,fv}`, `vgGetVectorSize` |
| Matrices | `vgLoadIdentity`, `vgLoadMatrix`, `vgGetMatrix`, `vgMultMatrix`, `vgTranslate`, `vgScale`, `vgShear`, `vgRotate` |
| Paths | `vgCreatePath`, `vgDestroyPath`, `vgClearPath`, `vgAppendPath`, `vgAppendPathData`, `vgModifyPathCoords`, `vgTransformPath`, `vgInterpolatePath`, `vgPathLength`, `vgPointAlongPath`, `vgPathBounds`, `vgPathTransformedBounds`, `vgDrawPath`, `vgGetPathCapabilities`, `vgRemovePathCapabilities` |
| Paint | `vgCreatePaint`, `vgDestroyPaint`, `vgSetPaint`, `vgGetPaint`, `vgSetColor`, `vgGetColor`, `vgPaintPattern` |
| Parameters | `vgSetParameter{i,f,iv,fv}`, `vgGetParameter{i,f,iv,fv}`, `vgGetParameterVectorSize` |
| Images | `vgCreateImage`, `vgDestroyImage`, `vgClearImage`, `vgImageSubData`, `vgGetImageSubData`, `vgChildImage`, `vgGetParent`, `vgCopyImage`, `vgDrawImage` |
| Pixels | `vgSetPixels`, `vgWritePixels`, `vgGetPixels`, `vgReadPixels`, `vgCopyPixels` |
| Masking | `vgMask`, `vgRenderToMask`, `vgCreateMaskLayer`, `vgDestroyMaskLayer`, `vgFillMaskLayer`, `vgCopyMask` |
| Filters | `vgColorMatrix`, `vgConvolve`, `vgSeparableConvolve`, `vgGaussianBlur`, `vgLookup`, `vgLookupSingle` |
| Fonts | `vgCreateFont`, `vgDestroyFont`, `vgSetGlyphToPath`, `vgSetGlyphToImage`, `vgClearGlyph`, `vgDrawGlyph`, `vgDrawGlyphs` |
| VGU | `vguLine`, `vguPolygon`, `vguRect`, `vguRoundRect`, `vguEllipse`, `vguArc`, `vguComputeWarpQuadToSquare`, `vguComputeWarpSquareToQuad`, `vguComputeWarpQuadToQuad`, `vguDropShadowKHR`, `vguGlowKHR`, `vguBevelKHR`, `vguGradientGlowKHR`, `vguGradientBevelKHR` |
| Extensions | `vgCreateEGLImageTargetKHR`, `vgIterativeAverageBlurKHR`, `vgParametricFilterKHR`, `VG_BLEND_*_KHR` (see below) |

### Extensions

The shim implements four of the six extensions in `vgext.h` and lists them
in `VG_EXTENSIONS`; it also advertises `VG_KHR_EGL_sync` (see the table). The extension entry points are exported by the library;
they have no `vgGetProcAddress`, so an application either links them directly
(define `VG_VGEXT_PROTOTYPES` before including `<VG/vgext.h>`) or gets them
from `eglGetProcAddress`; the EGL shim would have to forward the `vg*KHR`
names to `libOpenVG` for that (not done in this part).

| Extension | What is implemented |
|---|---|
| `VG_KHR_EGL_image` | `vgCreateEGLImageTargetKHR`: the EGLImage becomes a texture with `glEGLImageTargetTexture2DOES`, and the `VGImage` shares its storage. The size is read with `glGetTexLevelParameteriv` (GLES 3.1+); without it the call fails with `VG_ILLEGAL_ARGUMENT_ERROR`. The contents are treated as straight-alpha RGBA. |
| `VG_KHR_iterative_average_blur` | `vgIterativeAverageBlurKHR` and the three parameters `VG_MAX_AVERAGE_BLUR_DIMENSION_KHR` (256), `VG_AVERAGE_BLUR_DIMENSION_RESOLUTION_KHR` (1/16) and `VG_MAX_AVERAGE_BLUR_ITERATIONS_KHR` (16). The filter is a box of `dimX` x `dimY` pixels, applied `iterative` times; fractional sizes weight the two edge pixels. It runs as GPU passes when it can, otherwise on the CPU (see Filters). |
| `VG_KHR_advanced_blending` | All 23 modes, with the equations of the extension specification. The Porter-Duff ones are GL blend functions. The others read the destination in the fragment shader: with `GL_ARM_shader_framebuffer_fetch` when the driver has it (Mali), otherwise from a snapshot of the surface copied before each draw. The second program is built the first time such a mode is used. |
| `VG_KHR_parametric_filter` | `vgParametricFilterKHR` and the five VGU helpers `vguDropShadowKHR`, `vguGlowKHR`, `vguBevelKHR`, `vguGradientGlowKHR` and `vguGradientBevelKHR`, following the pseudo-code of the extension (`VGU_IMAGE_IN_USE_ERROR` is `0xF010`). Paints may be solid or linear gradients; only the colour ramp is used, with `PAD` spread, and its first stop must have alpha 0. The ramps are not premultiplied, so start them with the effect colour at alpha 0: a ramp that starts at transparent black darkens the colour at low alpha. Where the extension text is inconsistent the shim deviates: with no highlight paint `hblur` is taken as 0 (and `sblur` with no shadow paint), otherwise glow would be empty and drop shadow would be a difference of two blurs (build with `-DPF_LITERAL_SPEC=1` for the literal text); `objectAlpha` is read as `1 - innerEffect.a`; the blur is sampled bilinearly and is 0 outside the image; `vguGradientBevelKHR` also accepts ramps whose stops are all below 0.5, which the pseudo-code reads past the array for. `VG_FILTER_FORMAT_PREMULTIPLIED` has no effect, the maths is always premultiplied. Overlapping `src` and `dst` is `VG_ILLEGAL_ARGUMENT_ERROR`, as the extension says. |
| `VG_KHR_EGL_sync` | Advertised only. The string says that `eglCreateSyncKHR` may be used with this context. The fence is placed by the driver in the GLES stream the shim draws into, and the filters either run in that same stream (GPU path) or are synchronous on the CPU, so it covers all VG work. It is listed only when `eglQueryString(EGL_EXTENSIONS)` has `EGL_KHR_fence_sync` and `glGetString(GL_EXTENSIONS)` has `GL_OES_EGL_sync`. The shim does not intercept EGL: an application that binds `EGL_OPENVG_API` before `eglCreateSyncKHR` may get an error from the driver; with `EGL_OPENGL_ES_API` bound (as `vgtest` does) it works. |

For the EGL side, `vg_shim_image_export(VGImage, unsigned *tex)` (declared in
`vgshim.h`) returns the GL texture behind a `VGImage`: 0 on success, -1 for an
invalid handle, -2 for a child image. An EGL shim can use it to implement
`eglCreateImageKHR` with `EGL_VG_PARENT_IMAGE_KHR`.

Not implemented: `VG_NDS_paint_generation` and `VG_NDS_projective_geometry`.
`VG_KHR_EGL_sync` belongs to the EGL registry; the shim only advertises it.

### Limitations

- Image formats `BW_1`, `A_1` and `A_4` are not supported
  (`VG_UNSUPPORTED_IMAGE_FORMAT_ERROR`). Linear and sRGB variants of a
  format are stored identically; no gamma conversion is done, also in the
  filters (`VG_FILTER_FORMAT_LINEAR` has no effect).
- `VG_DRAW_IMAGE_STENCIL` draws like the normal mode. Colour transforms,
  rendering quality and the pixel layout state are stored and returned by
  the getters, but have no effect. There is no anti-aliasing.
- Path capabilities are not enforced.
- Only the float, `S_8`, `S_16` and `S_32` standard path datatypes exist.
- The shim uses the stencil buffer of the current framebuffer for strokes
  and clears it for each stroke; applications that rely on their own
  stencil contents must not mix them with `vgDrawPath(VG_STROKE_PATH)`.
- Overlapping scissor rectangles draw twice in the overlap.
- Dashed closed subpaths are split at the start point, so the first and
  last dash are not joined.
- Miter limits are checked in user space, not after the matrix.
- Image copies, `vgGetPixels`, `vgConvolve`, `vgSeparableConvolve`,
  `vgLookup` and `vgLookupSingle` read back through the CPU, so they are
  slow on large images; so are the other filters when they fall back to the
  CPU. The `vgu*KHR` helpers run a blur and allocate a temporary `A_8`
  image per call, and clear the error state on entry, as the extension
  pseudo-code does. A filter changes the GL state it touches (framebuffer,
  viewport, programs, texture units 0-2) and restores it before returning.
- One context per process.


## DirectX

Path: `API/DirectX`

Two layers:

1. `libd3dc10.so`: a native D3D10-style device on top of GLES 3.1/3.2. Plain C++
   (no COM, no Windows headers) with a flat C API, including a small DXGI-style
   swap chain (`dxgi_so.h`).
2. [Windows DLLs for Hangover](#windows-dlls-hangover): `dxgi.dll`, `d3d10.dll`
   and `d3d10_1.dll` on top of it, for ARM64 and x86-64 programs.

Status: early. On a Mali-G52 MC2 with Hangover 11.16 the x86-64 tests (triangle,
indexed cube, texture, blend / scissor states) render correctly and DirectX Caps
Viewer shows the adapter and its Direct3D 10 formats. This is a subset of D3D10:
do not expect games to run yet.

GL and EGL are not linked: the library loads the Mali driver itself (SPHAL) and
resolves every call from it, so it needs neither `libEGL` nor `libGLESv2`.

### Layout

- `Scripts/d3dc_so.cpp` – the C API (`d3dc_*`) over `d3dc::Device`
- `Scripts/dxgi_so.inc`, `Include/dxgi_so.h` – the native swap chain (`dxgi_*`)
- `Tools/dxgitest.cpp` – swap chain test in an X11 window
- `Wine/` – the Windows DLLs, the Wine bridge and the Windows test programs
- `Tools/d3dtest.cpp` – end-to-end test: HLSL → DXBC → triangle → readback
- `Include/d3dc_so.h` – public C header of the device
- `Include/d3dc_mali_driver.h` – loads the Mali driver (SPHAL), own EGL context,
  EGL fences and AHardwareBuffer → EGLImage helpers
- `Include/d3dc_gl_calls.h` – generated by `make d3d` from `nm -D` of the Mali
  driver (not checked in): the `gl*` / `egl*` functions it exports
- `Include/d3d_core.h` – the device: resources, views, states, draws, queries
- `Include/d3d10_caps.h` – feature level, adapter identity, limits, report
- `Include/d3d_format_map.h` – DXGI format → GL format table
- `Include/shader_xlat.h`, `Include/d3d_shader_xlat.h` – DXBC → SPIR-V → ESSL
- `Include/d3d_clip_emul.h`, `Include/d3d_snorm_xlat.h` – shader rewrites
  (clip space, norm16 formats)
- `Include/gles_ctx.h` – GL function loader; with `D3DC_MALI_DIRECT` it asks
  `d3dc_mali_driver.h` instead of `libEGL`

### Dependencies

    pkg install clang make binutils spirv-cross

- **vkd3d-shader** (library and headers, same version): DXBC → SPIR-V. It is
  LGPL-2.1+ and is linked dynamically; it is not bundled. To use a local build:

      make d3d VKD3D_LIBS="-L$HOME/vkd3d-2.1/build/.libs -lvkd3d-shader -Wl,-rpath,$HOME/vkd3d-2.1/build/.libs"

- **SPIRV-Cross** C API (system package, same `SPV_LIBS` as the OpenGL shim):
  SPIR-V → GLSL ES.
- **The Mali driver** (`/vendor/lib64/egl/libGLES_mali.so`), loaded at run time
  with `mali_sphal.h` (`API/EGL/Include`). At build time `nm` reads it to
  generate `d3dc_gl_calls.h`, so `make d3d` must run on the device; for another
  driver path use `make d3d MALI_GL_LIB=/path/to/libGLES_mali.so`.
- Headers: `dxgiformat.h` from mingw-w64 (`src/mingw-w64/Include`),
  `vkd3d_shader.h` (`src/vkd3d/Include`), plus `gl_desktop_astc.h`,
  `gl_bc_snorm.h` and `decal_depth_bias.h` from this repository.

### Build

    make d3d               # build/libd3dc10.so (+ API/DirectX/Include/d3dc_gl_calls.h)
    make d3dtest           # bin/d3dtest

`--no-undefined` is on and `-lEGL` / `-lGLESv2` are not linked, so a direct
`gl*` call that bypasses the loader shows up as a link error. (`decal_depth_bias.h`
calls `glGetIntegerv`; `d3dc_so.cpp` redirects it to the driver.)

### Usage

The API is declared in `d3dc_so.h`; link with `-ld3dc10` (or `dlopen`).

    #include "d3dc_so.h"

    d3dc_device dev = d3dc_create();       /* own EGL context if none is current */
    d3dc_report(dev);                      /* prints the D3D10 caps report */
    /* ... d3dc_create_buffer, d3dc_create_texture2d, d3dc_draw ... */
    d3dc_destroy(dev);

Test (needs the Mali driver and vkd3d-shader at run time):

    make d3dtest VKD3D_LIBS="-L$HOME/vkd3d-2.1/build/.libs -lvkd3d-shader -Wl,-rpath,$HOME/vkd3d-2.1/build/.libs"
    ./bin/d3dtest

`d3dtest` compiles a `vs_4_0` / `ps_4_0` pair with vkd3d's HLSL front end, draws
a colored triangle into a 64×64 `R8G8B8A8_UNORM` render target, reads it back and
checks the clear color, the interpolated center pixel, the vertex colors and the
orientation. The exit code is the number of failed checks.

The API covers: device and caps (`d3dc_get_info`, `d3dc_format_support`,
`d3dc_check_multisample_quality_levels`), buffers, Texture2D/3D/cube, SRV/RTV/DSV,
samplers, VS/GS/PS from DXBC, input layouts, rasterizer / depth-stencil / blend
states, the IA/VS/GS/PS/RS/OM binding calls, clears, the four draw calls,
`d3dc_update_subresource`, `d3dc_map`, copy, resolve, `d3dc_generate_mips`,
`d3dc_present`, `d3dc_readback_texture` and queries. Numeric values of all
enums and flags are the D3D10 ones. `d3dc_*_desc_default()` fills a descriptor
with the D3D10 defaults; a zeroed descriptor is not the default.

The native swap chain (`dxgi_so.h`, also in `libd3dc10.so`) presents to an
`ANativeWindow`, to an X11 window (CPU copy) or headless. It returns HRESULT
values but is not the COM `dxgi.dll`. To test it with Termux:X11:

    pkg install libx11
    make dxgitest VKD3D_LIBS="..."     # same value as for d3d
    DISPLAY=:0 ./bin/dxgitest

### Context

A GLES context must be current on the calling thread for every call. If one
already is, `d3dc_create()` uses it and leaves it alone. If not, it creates its
own (EGL pbuffer, ES 3.2 with a fallback to 3.1) and makes it current;
`d3dc_destroy()` then destroys it (the EGL display is left initialized: it may
be shared). `d3dc_create_ex(minor, w, h)` chooses the ES version and the pbuffer
size (the size of the default framebuffer). `d3dc_owns_context()` tells which
case applies. The current context is state of the Mali driver, so a context made
current by anything else that loads the same driver in the process (this
repository's EGL shim, for example) is found.
`d3dc_make_current()` / `d3dc_release_current()` move an own context between
threads. The device is not thread safe. Geometry shaders need ES 3.2.

### Environment variables

| Variable | Effect |
|---|---|
| `D3D10_FEATURE_LEVEL` | `10_0` (default) or `10_1`: the feature level that is claimed |
| `D3D10_VRAM_MB` | dedicated video memory reported to applications, in MB |
| `D3DC_MALI_LIB` | path of the Mali driver to load (default `/vendor/lib64/egl/libGLES_mali.so`) |
| `MALI_DRIVER` | like `D3DC_MALI_LIB`, but loaded with `RTLD_DEEPBIND` and without SPHAL (see `mali_sphal.h`) |
| `GL_DEBUG` / `MALI_DEBUG` | `1`: print how the driver was loaded and which EGL extensions it has |

### How it works

- **Driver access:** `d3dc_mali_driver.h` loads the driver once with
  `mali_sphal_load()` and resolves each function with `dlsym`, then
  `eglGetProcAddress` for extension functions. `d3dc_gl_calls.h` lists what the
  driver exports (`d3dc_mali::has()`); the prototypes stay in `d3d_core.h`.
- **Sync and zero copy:** the header also has EGL fence helpers
  (`createFence`, `createNativeFence`, `importNativeFence`, `waitFence`,
  `dupFenceFd`) and `ahbToImage()` (AHardwareBuffer → EGLImage, through
  `eglGetNativeClientBufferANDROID` or the `libnativewindow.so` function
  `android::AHardwareBuffer_to_ANativeWindowBuffer`). They are not part of the
  C API or the device yet.
- **Shaders:** DXBC goes through vkd3d-shader to SPIR-V once per shader, with
  explicit bindings. The VS [+ GS] + PS combination is then turned into ESSL by
  SPIRV-Cross once per combination, and cached.
- **BCn textures:** BC1-BC5 and BC7 are transcoded on the GPU to ASTC 4×4,
  per mip level. BC4/BC5_SNORM use native `R8_SNORM` / `RG8_SNORM`.
- **Norm16 formats** (`R16`, `RG16`, `RGBA16` UNORM / SNORM) are emulated with
  integer textures and manual filtering in the shader (no mip filtering,
  clamp-to-edge only, not usable as render targets yet).
- **Dual-source blending** (`SRC1_*`) is emulated in the pixel shader with
  framebuffer fetch. Without it, the blend factor falls back to `ONE` and a
  message is logged.
- **Depth bias clamp:** ES has no `polygon_offset_clamp`; an approximation is
  available through `d3dc_set_depth_bias_clamp_emulation()`.
- **Clip space:** the D3D clip space is converted to GL's in the generated
  vertex and geometry shaders.
- **MSAA:** multisampled Texture2D, resolve with `glBlitFramebuffer`.
  `Texture2DMS.Load` needs `ps_4_1`, as SM4.0 only allows a literal sample index.
- **Queries:** event, occlusion, occlusion predicate and timestamp. Occlusion
  uses `GL_ANY_SAMPLES_PASSED`, so the result is 1 or 0, not a sample count.
  Timestamps use `GL_EXT_disjoint_timer_query` (nanosecond ticks).
- **Feature level:** 10_0 is claimed even when a requirement is not met, since
  most applications only test the level. `d3dc_report()` and `d3dc_get_info()`
  list the gaps, and `honest_level` is what the measurements alone allow. 10_1
  is only claimed when `D3D10_FEATURE_LEVEL=10_1` is set.

### Limitations

- Mali only: the driver is loaded from the vendor namespace and the library does
  not fall back to `libEGL` / `libGLESv2`.
- `libd3dc10.so` itself has a C API, not the COM ABI. `d3dc_present` blits into
  framebuffer 0; use `dxgi_so.h` for a swap chain.
- No stream output, `SV_ViewportArrayIndex`, multisampled arrays, pipeline
  statistics, 1D textures or buffer SRVs.
- Depth formats in Texture3D are not supported.
- An SRV covers a mip range but all array slices (GLES has no texture views).
  An RTV/DSV covers one slice or all slices of an array, not a partial range.
- BCn textures are sampled only (never render targets), partial updates are
  refused, and they cannot be mapped for reading. BCn in 3D needs
  `GL_KHR_texture_compression_astc_sliced_3d`, except BC4/BC5_SNORM.
- Emulated norm16 textures: no mip filtering, clamp-to-edge addressing only,
  and they cannot be render targets yet.
- The Mali-G52 reports 4 simultaneous render targets (D3D10 requires 8), so
  `honest_level` is below 10_0 there; 10_0 is still claimed (see above) and
  applications that bind more than 4 render targets fail. The caps probe also
  reports no linear filtering of 32-bit float textures.
- Depth bias clamp is an approximation.
- Only views and queries can be destroyed (`d3dc_destroy_view`,
  `d3dc_destroy_query`); other resources are freed with the device.
- Known mismatch: `d3dc_format_support` reports `R16_UNORM` as a render target,
  although emulated norm16 textures cannot be one.

### Windows DLLs (Hangover)

    Windows program (ARM64, or x86-64 through FEX)
      -> dxgi.dll / d3d10.dll / d3d10_1.dll      (PE, COM)
      -> malibridge.dll -> malibridge.so          (Wine unix call)
      -> libd3dc10.so -> Mali GLES

`malibridge` has its own name, so no file of the Hangover installation is
replaced.

#### Requirements

- Hangover Wine in `$PREFIX/opt/hangover-wine` (override: `WINE_DIR`)
- llvm-mingw in `$PREFIX/opt/llvm-mingw-w64` with the aarch64, arm64ec and
  x86_64 targets (`MINGW_DIR` overrides where `build_ec.sh` takes runtime objects)
- `llvm-nm`, `llvm-ar`, `llvm-dlltool`, `llvm-readobj`
- an X server such as Termux:X11

#### Build

    make d3d VKD3D_LIBS="..."
    bash API/DirectX/Wine/build.sh       # ARM64            -> build/wine/
    bash API/DirectX/Wine/build_ec.sh    # x86-64 (ARM64EC) -> build/wine-ec/

Run `build.sh` first: it also builds the Unix side that `build_ec.sh` copies.

#### Run

x86-64 programs:

    export DISPLAY=:0
    ./build/wine-ec/run.sh                          # dxinfo.exe
    ./build/wine-ec/run.sh build/wine-ec/cube.exe
    ./build/wine-ec/run.sh /path/to/program.exe

`build/wine-ec/run.sh` uses its own prefix, `~/.wine-mali`, and copies the DLLs
into its `system32` on every run. The main Wine prefix is not touched.

ARM64 programs: `./build/wine/run.sh [program.exe]`, with `dxgi.dll`, `d3d10.dll`,
`d3d10_1.dll` and `malibridge.dll` from `build/wine/` next to the program. A
program that loads DLLs only from `system32` needs them copied there too (use a
separate prefix). An x86-64 program cannot load the ARM64 DLLs.

| Test (x86-64) | Shows |
|---|---|
| `dxinfo.exe` | adapter, format support, MSAA |
| `tri.exe` | vertex buffer, HLSL shaders, swap chain |
| `cube.exe` | index and constant buffers, `Map`, depth, culling |
| `texture.exe` | texture, shader resource view, sampler |
| `states.exe` | blending, scissor, rasterizer state |

#### What is implemented

- DXGI: factory, one adapter and its description.
- Device: `D3D10CreateDevice`, `D3D10CreateDevice1` (feature level 10.0 only),
  `D3D10CreateDeviceAndSwapChain`, `CheckFormatSupport`,
  `CheckMultisampleQualityLevels`.
- Resources: buffers, Texture2D, render target / shader resource / depth stencil
  views, `UpdateSubresource`, `Map` of dynamic buffers.
- Pipeline: vertex and pixel shaders, input layouts, vertex / index / constant
  buffers, samplers, rasterizer / depth-stencil / blend states, one viewport,
  scissor rectangles, clears, `Draw`, `DrawIndexed`.

#### Limitations of the DLLs

- Feature level 10.0, hardware driver type only. No D3D11 or D3D12:
  `D3D11CreateDevice` reports unsupported in the prefix with these DLLs.
- DXGI has no outputs, no `IDXGIDevice` and no `IDXGIFactory::CreateSwapChain`.
- Swap chain: windowed only, `R8G8B8A8_UNORM` or `B8G8R8A8_UNORM`, no MSAA, no
  resize. Every frame is read back and drawn with GDI, so it is slow; the sync
  interval is ignored.
- No Texture1D / 3D, cube maps, staging resources, CPU read-back, copies,
  resolve, mip generation, instancing, geometry shaders, stream output or queries.
- Only the first render target is bound. View descriptors are ignored: RTV / DSV
  use mip 0 of the first slice, SRV all mips of the first slice.
- `GetDesc` and most `Get*` methods do nothing; `ClearState` is a no-op.
- Bound objects are not referenced: keep them alive while they are bound. Only
  views are freed before the device is released.
- Use the device from one thread.
- Unimplemented device methods print `[mali-d3d10] not implemented: <name>` once.

#### Troubleshooting

- `import_dll ... not found` or `c000007b`: the DLL architecture does not match
  the program, or the x86-64 build is not ARM64X (`build_ec.sh` checks this).
- D3D9 / DirectDraw show an NVIDIA card: they are Wine's own `wined3d`, which
  does not recognize the `ARM` vendor. They do not use these DLLs.
- `err:nsi`, `dnsapi`, `winebth` messages come from Wine on Android.
- To start over, delete `~/.wine-mali`.

### Build vkd3d-shader from source

**build vkd3d:** (I suggest at `$HOME` or `~/`)
```bash
wget https://dl.winehq.org/vkd3d/source/vkd3d-2.1.tar.xz
tar -xf vkd3d-2.1.tar.xz
cd vkd3d-2.1 && mkdir -p build && cd build
../configure --prefix=$PREFIX --disable-static --without-ncurses
make -j4 vkd3d_version.h include/private/vkd3d_version.h
make -j4 libvkd3d-shader.la
```
The library is at `vkd3d-2.1/build/.libs/libvkd3d-shader.so`.

**For makefile:**
```bash
make d3d VKD3D_LIBS="-L$HOME/vkd3d-2.1/build/.libs -lvkd3d-shader -Wl,-rpath,$HOME/vkd3d-2.1/build/.libs"
```

## Roadmap

- real implementations for the OpenGL 4.6 extensions that are only advertised
  today (see the OpenGL limitations)
- and much more!
- hook ASTC → BCn into the upload path (optional per-texture block cache)
- OpenVG: `BW_1`/`A_1`/`A_4` formats, gamma-correct filters, the NDS extensions, anti-aliasing
- DirectX: tests, resource destroy calls, stream output, `SV_ViewportArrayIndex`, the COM / DXGI layer

## Notes from Arm engineers

Answers from Arm's Mali engineers (Arm Developers Discord, `#mobile`,
October 2026) that shaped design decisions in this project. They are
informal community answers, not official Arm documentation.

### Framebuffer fetch vs. dual-source blending

For `GL_ARM_shader_framebuffer_fetch` with MRT (e.g. a G-buffer), the cost
depends on the hardware generation. There is no practical difference
between framebuffer fetch and dual-source blending: both use the same
hardware path. Background: the Arm blog post
[Vulkan subpasses: the good, the bad and the ugly](https://developer.arm.com/community/arm-community-blogs/b/mobile-graphics-and-gaming-blog/posts/vulkan-subpasses-the-good-the-bad-and-the-ugly).

This is why `EXT_blend_func_extended` can be emulated with
`gl_LastFragColorARM` on Mali-G52 (Bifrost).

### Texture compression rate query

For `GL_EXT_texture_storage_compression`:

1. Call `glGetInternalformativ()` with
   `GL_NUM_SURFACE_COMPRESSION_FIXED_RATES_EXT` to get the number of rates.
2. Allocate memory for the rate list.
3. Call `glGetInternalformativ()` with `GL_SURFACE_COMPRESSION_EXT` to get
   the supported rates for the format.

### AFBC and AHardwareBuffer usage flags

- Any surface with `CPU_READ` usage is expected to disable framebuffer
  compression (AFBC). For GPU-only compression, avoid `CPU_READ` and use
  GPU usage flags only.
- Gralloc formats must be the lowest common denominator of all hardware
  that touches the surface (GPU, display, camera ISP, video). Minimize the
  number of hardware blocks involved.
- Whether AFBC survives to display scanout depends on the display
  hardware and the vendor's gralloc, which is outside Arm's control. For a
  specific device, ask the silicon vendor.
- Arm's reference implementation:
  [Mali Android Gralloc Module](https://developer.arm.com/downloads/-/Mali%20Android%20Gralloc%20Module).
  OEMs customize it, so it is a starting point only.

**Observed on MediaTek (Mali-G52):** for `AB24` (BGRA8888) the driver
exposes 13 DMA-BUF modifiers (LINEAR plus several AFBC layouts), while for
`AR24` (RGBA8888) only LINEAR is exposed. In practice AFBC works with
`AHARDWAREBUFFER_FORMAT_B8G8R8A8_UNORM` and falls back to linear for RGBA.
This is a device observation, not a statement from Arm. The WSI layer
should therefore query `eglQueryDmaBufModifiersEXT` per format at runtime
instead of assuming a layout.

### Subgroup size

On Mali-G52 subgroup operations are always 8 wide. `VK_KHR_shader_quad_control`
is supported from the Mali-G57/G77 generation onward, for Vulkan only;
OpenGL ES has no equivalent.

### Native fence lifetime (open question)

When extracting a native fence with `eglCreateSyncKHR` and
`eglDupNativeFenceFDANDROID`, destroying the `EGLSyncKHR` right after the
dup can cause problems on some MediaTek drivers. Arm did not confirm the
correct lifetime, nor the behavior of `EGL_ARM_implicit_external_sync`.
Until then, keep the sync object alive until the duplicated fd has
signaled.

### ASTC transcoding (BCn → ASTC 4×4)

Based on Arm engineers’ guidance (Discord `#mobile`) and Mali limitations,
`gl_desktop_astc.h` implements on-the-fly BCn → ASTC 4×4 via compute shaders.

- **Why compute?** ASTC is an API-level format: the GPU cannot render into
  ASTC directly (no ROP path). Transcode is decode BCn → encode ASTC in
  compute, then upload blocks to an ASTC texture (e.g. via PBO).
- **Block size (UI):** prefer **4×4**; 5×5 / 6×6 when quality allows.
  Text and fine gradients compress poorly at larger sizes. This encoder
  targets 4×4 only.
- **No AHB flags:** unlike AFBC, ASTC is not framebuffer compression; there
  are no special AHardwareBuffer usage flags for it.
- **Encoder limits:** single-partition, 4×4 weight grid, \~8 bpp (CEM 8 RGB /
  CEM 12 RGBA). No multi-partition, no BC6H (HDR). Quality roughly BC1–BC7
  for UI/albedo; below `astcenc -medium`.
- **Double lossy:** BCn → ASTC re-compresses already lossy data; prefer
  original RGBA when available.
- **Multi-vendor note:** GPU encoding is viable, but each vendor may need
  its own tuned compute path.
  
### Further reading

- [Mobile Application GPU Optimization Guide (MAGOG)](https://arm-software.github.io/magog/)
- [Arm GPU Best Practices](https://support.arm.com/documentation/101897/0400/)

## GBM

Path: `API/EGL/GBM`

A `libgbm.so.1` replacement that allocates buffers as Android
`AHardwareBuffer`s instead of using Mesa. It lets EGL/X11 code that expects
GBM run on the Mali blob.

### Layout

- `Scripts/libgbm_ahb.c` – the whole library in one file

### Dependencies

    pkg install clang make mesa

`mesa` is only needed for the header (`gbm.h`). At runtime
`libnativewindow.so` is loaded from the system.

### Build

    make gbm               # build/libgbm.so.1

### Environment variables

| Variable | Effect |
|---|---|
| `GBM_DEBUG=1` | Log buffer allocation and native handle contents |
| `GBM_FORCE_LINEAR=1` | Always request CPU access, which disables AFBC |
| `GBM_EXTRA_USAGE=0x...` | Extra AHardwareBuffer usage bits (e.g. a vendor "no AFBC" flag) |
| `GBM_FD_INDEX=<n>` | Force which native-handle fd is returned by `gbm_bo_get_fd` |

### How it works

- **Buffers:** `gbm_bo_create` allocates an `AHardwareBuffer` with GPU
  color-output and sampled usage. Formats are mapped to HAL formats
  (ARGB/XRGB8888 to BGRA8888, ABGR8888 to RGBA8888, RGB565, ...).
- **AFBC vs. linear:** without CPU usage, Mali gralloc picks a compressed
  (AFBC) layout. Buffers requested with `SCANOUT`, `LINEAR`, `WRITE` or
  `CURSOR`, or with `GBM_FORCE_LINEAR`, get CPU read/write usage, which makes
  them linear. `gbm_bo_get_modifier` reports `LINEAR` or `INVALID`
  accordingly. See [Notes from Arm engineers](#notes-from-arm-engineers).
- **Handles and fds:** `gbm_bo_get_handle().ptr` returns the
  `ANativeWindowBuffer*` for the EGL shim. `gbm_bo_get_fd` returns a dup of
  the dma-buf fd found in the native handle.
- **Surfaces:** a pool of 3 buffers. Besides the standard
  `lock_front_buffer`/`release_buffer`, extra entry points
  (`gbm_surface_ahb_dequeue`, `gbm_surface_ahb_queue`,
  `gbm_surface_ahb_size`) let the EGL shim drive the pool.
- **DRM hooks:** if a shim `libdrm.so.2` is loaded, buffers are registered
  with it via `drm_ahb_register`/`drm_ahb_unregister`.

### 10-bit formats

`ABGR2101010` and `XBGR2101010` share one buffer layout (`R10G10B10A2`). If the
driver refuses an `XB30` dma-buf image, EGL imports it as `AB30`, so the alpha
bits are kept. The emulated KMS planes still list 8-bit formats only.

### Limitations

- `gbm_bo_import` is not implemented.
- `gbm_bo_map` only works on buffers with CPU access (linear).
- Single plane formats only; no multi-planar or modifier negotiation.
- Surfaces are not thread-safe.

## GLES

Path: `API/GLES`

A GLES 1.x / 2.0 / 3.x shim over the Mali blob. All GLES entry points are
forwarded to the vendor driver; on top of that, a direct WSI presents the
frames through DRI3/Present with no CPU copy.

### Layout

- `Scripts/libGLESv2_shim.c` – trampolines, WSI, swap logic
- `Include/gles_list.h` – list of forwarded GLES functions
- `API/EGL/Include/mali_sphal.h` – Mali driver loader (shared with EGL)

### Dependencies

    pkg install clang make libxcb

### Build

    make gles              # build/libGLESv2.so.2

One library is built; `libGLESv2.so`, `libGLESv3.so`, `libGLESv1_CM.so.1`
and `libGLESv1_CM.so` are copy to it.

### Usage

    LD_LIBRARY_PATH=$PWD/build ./your_app

### Environment variables

| Variable | Effect |
|---|---|
| `GL_DEBUG=1` | Verbose logging (`MALI_DEBUG` and `EGL_DEBUG` also work) |
| `SHIM_DMABUF=0` | Disable the zero-copy WSI, use the original path |
| `SHIM_SYNC=finish\|flush\|implicit` | Sync before Present (default: EGL fence; `implicit` uses `EGL_ARM_implicit_external_sync`) |
| `SHIM_PRESENT_COPY=1` | Present with the `COPY` option |
| `SHIM_FORMAT=1\|5` | Force AHB format: 5 = BGRA8888, 1 = RGBA8888 + swizzle |
| `SHIM_W`, `SHIM_H` | Size of the window and buffers (default 1280x720) |
| `SHIM_REAL_SWAP=1` | Also call the driver's real `eglSwapBuffers` |

### How it works

- **Forwarding:** every function in `gles_list.h` is an aarch64 trampoline
  that jumps to the pointer resolved from the Mali driver at load time.
  The driver is opened through SPHAL by a constructor.
- **Offscreen rendering:** on first use the shim creates an offscreen FBO
  (RGBA8 texture + depth/stencil). `glBindFramebuffer(0)` is redirected to
  it, so the application renders there instead of to a window surface.
- **Swap:** `eglSwapBuffers` runs a GPU pass that flips Y, swizzles if
  needed and forces alpha to 1, writing into one of 3 buffers.
- **Buffers:** each is an `AHardwareBuffer` with CPU_READ usage (linear,
  no AFBC), imported twice: as an X pixmap (DRI3 `PixmapFromBuffer`) and as
  an `EGLImage` bound to a texture. BGRA is tried first (native for X);
  if it fails, RGBA with a swizzle in the blit shader.
- **Present:** a worker thread waits on an EGL fence, then calls
  `xcb_present_pixmap`. `PresentIdleNotify` marks a buffer free again; if
  no event arrives within 300 ms, waiting is disabled automatically.
- **Lazy init:** the WSI starts on the first `glBindFramebuffer(0)` or
  `eglSwapBuffers` with a GLES 3 context. It saves and restores the GL
  state it touches.
- **EGL shim:** if the EGL shim from this project is loaded
  (`shim_x11_default_fbo` found), the WSI in this library is disabled and
  the EGL shim handles presentation.

### Limitations

- aarch64 only.
- Zero-copy applies only to GLES 3 contexts; GLES 1/2 contexts use the
  original driver path.
- The shim creates its own X window of `SHIM_W` x `SHIM_H`; there is no
  resize handling.
- One context and one window per process.
- The default framebuffer is emulated: its contents are the application's
  FBO, not a real window surface.

### GPU timestamps (`GL_EXT_disjoint_timer_query`)

On Mali-G52, `glGetInteger64v(GL_TIMESTAMP_EXT)` and `glQueryCounterEXT` use
unrelated clocks. The GLES shim puts both on `CLOCK_MONOTONIC`: a timestamp
query is a native fence, and its result is the kernel signal time of that fence.
`GL_TIME_ELAPSED_EXT` stays native. `SHIM_TIMER=0` restores the driver
behaviour. Desktop GL and GLX are not covered.

## EGL

Path: `API/EGL`

A `libEGL.so.1` that wraps the Mali blob and adds X11 window surfaces.
Applications can create windows with Xlib or xcb, or render through GBM,
without an EGL X11 platform in the driver.

### Layout

- `Scripts/egl_x11_shim.c` – EGL API, platforms, surfaces, zero-copy WSI
- `Scripts/wsi_wayland.c`, `Include/wsi_wayland.h` – Wayland transport (linux-dmabuf, `wl_buffer.release`, frame callbacks)
- `Include/shim_wayland.inc` – Wayland display/surface glue, included by `egl_x11_shim.c`
- `Scripts/wl_server.c`, `Include/wl_server.h` – `EGL_WL_bind_wayland_display` (`wl_drm` server side)
- `Include/wsi_egl_x11.h`, `mali_sphal.h`, `mali_native_fence.h` – fallback WSI, driver loader, native fence helper
- `src/mesa/src/egl/wayland/wayland-drm/wayland-drm.xml` – `wl_drm` protocol (from Mesa)
- `build/wayland/` – generated by `wayland-scanner` (not in git): `linux-dmabuf-client.h`, `linux-dmabuf-protocol.c`, `wayland-drm-server-protocol.h`, `wayland-drm-protocol.c`

### Dependencies

      pkg install clang make libxcb vulkan-headers libglvnd-dev libwayland libwayland-protocols

### Build

    make egl               # build/libEGL.so.1
    make protocols         # only regenerate the Wayland protocol files
    
### Usage

    LD_LIBRARY_PATH=$PWD/build ./your_app

### Environment variables

| Variable | Effect |
|---|---|
| `EGL_DEBUG=1` | Verbose logging (`MALI_DEBUG`, `GL_DEBUG` also work) |
| `SHIM_DMABUF=0` | Skip zero-copy, use the fallback WSI |
| `SHIM_BUFFERS=<n>` | Number of presented buffers (default 4, max 8) |
| `SHIM_MAILBOX=1` | Drop the frame when no buffer is free instead of waiting |
| `SHIM_SYNC=finish\|flush\|implicit\|native` | Sync before Present (default: EGL fence) |
| `SHIM_FORMAT=1\|5` | AHB format: 5 = BGRA, 1 = RGBA + swizzle |
| `SHIM_IMPORT=native\|dmabuf` | Restrict the EGLImage import method |
| `SHIM_AFBC=1` | Try an AFBC-compressed application texture |
| `SHIM_PRESENT_COPY=1` | Present with the `COPY` option |
| `SHIM_EVENT_THREAD=0` | No event thread (this also disables resize detection) |
| `SHIM_OPAQUE=1` | Force alpha to 1 on 32-bit windows |
| `SHIM_STATS=1` | Print app/presented/shown FPS, dropped/skipped counts and timing (with `EGL_DEBUG=1`) |
| `SHIM_GBM=1` | `eglGetDisplay` returns the GBM platform display |
| `SHIM_ES1=1` | Desktop GL requests create ES 1 contexts |
| `WSI_NO_UPGRADE=1` | Do not upgrade ES2 contexts to ES3 |
| `WSI_FPS`, `WSI_VSYNC`, `WSI_STATS` | Fallback WSI: frame cap, vsync gating, diagnostics |
| `SHIM_DRM_PRIMARY`, `SHIM_DRM_RENDER`, `SHIM_LIBDRM` | DRM node names for the device extensions |
| `SHIM_STALL_MS=<ms>` | Force VSYNC pacing once a swap or fence wait takes this long (default 250, `0` disables) |
| `SHIM_WAYLAND=1` | `eglGetDisplay` returns the Wayland platform display |
| `SHIM_WL_ALPHA=1` | Wayland surfaces use ARGB8888 instead of XRGB8888 |
| `SHIM_WL_FORCE_SHM=1` | Wayland: force the wl_shm CPU path even when dmabuf is available |
| `SHIM_NO_CONFIGURE=1` | Do not send the synthetic ConfigureNotify (X11) |
| `EGL_API=GL\|GL_ES` | Restrict the client API exposed by configs and `eglQueryString` |
| `SHIM_LIBGL` | Full path of the `libGL` used for desktop GL emulation |
| `SHIM_WL_THREAD=1` | Wayland: read the socket on a background thread (default: the app thread reads it inside `eglSwapBuffers`) |

### How it works

- **Platforms:** `EGL_PLATFORM_X11_EXT`, `EGL_PLATFORM_XCB_EXT`,
  `EGL_PLATFORM_GBM_KHR`, `EGL_PLATFORM_WAYLAND_KHR`, surfaceless and device. The Mali driver is
  loaded lazily through SPHAL and every other call is forwarded to it.
- **Window surfaces:** the application renders into an offscreen FBO.
  On swap, a GPU pass flips Y (and swizzles if needed) into one of N
  `AHardwareBuffer`s, which are shared as DRI3 pixmaps and EGLImages.
  A worker thread waits for the fence and calls `xcb_present_pixmap`.
  `PresentIdleNotify`, read on a separate xcb connection, frees buffers.
  `eglSwapBuffersWithDamageKHR/EXT` rectangles are clipped, converted from
  EGL bottom-left to X11 top-left coordinates and passed as the Present
  update region; ordinary swaps also send an explicit full-window region so
  the server does not collapse queued vsynced frames.
- **Resize:** `ConfigureNotify` is handled on the event thread and the
  buffers are rebuilt on the next swap.
- **Fallback:** if zero-copy fails (or the context is not ES3/ES1-X11), the
  legacy WSI in `wsi_egl_x11.h` renders into a back FBO and flips it.
  X11 fixed-function GLES1 contexts use the same zero-copy AHB/DRI3 present
  path with an `OES_draw_texture` flip into the slot FBO.
- **Contexts:** ES2 contexts are upgraded to ES3 when possible.
  `eglBindAPI(EGL_OPENGL_API)` is mapped to OpenGL ES.
- **GBM:** surfaces created from `libgbm.so.1` (this project) are
  rendered into the GBM buffer pool directly.
- **Extensions:** adds or emulates `EGL_KHR_debug`, `EGL_EXT_sync_reuse`,
  `EGL_MESA_drm_image`, `EGL_MESA_image_dma_buf_export`, `EGL_EXT_device_*`,
  `EGL_KHR_swap_buffers_with_damage`, `EGL_EXT_swap_tearing_hint`,
  `EGL_WL_create_wayland_buffer_from_image` and `EGL_WL_bind_wayland_display`.
- **GLES shim:** `libGLESv2` detects `shim_x11_default_fbo` here and
  switches its own WSI off.
- **Swap pacing:** `eglSwapInterval` and `EGL_SWAP_TEARING_HINT_EXT`
  (set with `eglSurfaceAttrib` on the current surface) are evaluated per
  swap. With interval >= 1 (or interval 0 with `VSYNC` hint / mailbox), X11
  Present requests are serialized: at most one in flight, paced by the
  server's Present completion/idle events, so app FPS follows the display
  refresh and reported `presented->idle` is one vblank. In mailbox mode the
  newest queued frame wins and older queued frames are skipped after their
  fences complete. Interval 0 with `DEFAULT` presents asynchronously with
  the Present `ASYNC` option. If a swap or fence wait takes longer than
  `SHIM_STALL_MS`, the surface switches to `VSYNC` behaviour until it is
  recreated. `EGL_BUFFER_AGE_EXT` reports 0 before first present/after
  resize and 1 on the persistent dmabuf surface. The tearing hint is
  write-only: querying it returns `EGL_BAD_ATTRIBUTE`.
- **Wayland:** window surfaces (`wl_egl_window`) use the same offscreen FBO and
  GPU pass as X11. `zwp_linux_dmabuf_v1` is bound at v4 when available and its
  format table is parsed; only linear buffers are used because the shim
  allocates linear `AHardwareBuffer`s. The AHardwareBuffers are shared as `wl_buffer`s
  through `zwp_linux_dmabuf_v1` and presented with `wl_surface.attach/commit`.
  `wl_buffer.release` frees slots and `wl_egl_window_resize` triggers a rebuild
  on the next swap. If the compositor offers no usable dmabuf format, or
  `SHIM_WL_FORCE_SHM=1` is set, the surface falls back to `wl_shm` and copies
  each completed frame with `glReadPixels`.

### Limitations

- Pixmap surfaces are not supported.
- One X connection and display per process.
- Zero-copy requires GLES 3, except X11 GLES 1 fixed-function contexts, which
  use the zero-copy AHB/DRI3 path with an `OES_draw_texture` blit. GLES 2
  contexts are upgraded to GLES 3 when possible; other paths require GLES 3.
- Up to 64 contexts and 4 initialized displays.
- Swap tearing hint: stored but unused on GBM surfaces; the fallback WSI
  only toggles `ASYNC` (no mailbox).
- Stall fallback to `VSYNC` is per surface and is not reverted
  automatically.
- Wayland: zero-copy only, GLES 3 required, no fallback WSI.
- Wayland: needs `zwp_linux_dmabuf_v1` version >= 2 in the compositor and
  accepts only ARGB8888/XRGB8888.
- `eglCreateWaylandBufferFromImageWL` uses `create_immed`: a rejected format or
  modifier is a protocol error and closes the connection.
- AHardwareBuffers are exported with the INVALID modifier. AFBC buffers will not
  display correctly in the compositor.
- `AHardwareBuffer_to_ANativeWindowBuffer` called directly by the app bypasses
  the AHB mapping, so `eglCreateWaylandBufferFromImageWL` cannot export those images.
- `eglBindWaylandDisplayWL` must be called from the compositor's event-loop thread.

### Wayland extensions

- `eglCreateWaylandBufferFromImageWL` creates a client-side `wl_buffer` from an
  EGLImage on a Wayland display. It works for images created with
  `EGL_LINUX_DMA_BUF_EXT`, and for images created from an AHardwareBuffer
  obtained through `eglGetNativeClientBufferANDROID` (the shim keeps a
  dup of the dma-buf fd). Anything else returns `EGL_BAD_MATCH`.
- `EGL_WL_bind_wayland_display` (optional) exposes `wl_drm` on a compositor
  display. Only `create_prime_buffer` with one ARGB8888/XRGB8888 plane is
  supported.

## DRM

Path: `API/drm`

A kernel-less `libdrm.so.2`. Buffers are backed by `AHardwareBuffer`, and
the KMS side (one CRTC, one connector, one plane) is emulated in
userspace. It lets DRM/KMS and GBM applications run without `/dev/dri`.
`API/drm/Sinks/libdrm_ahb_log.c` is a reference sink that logs flips.

### Layout

- `Scripts/libdrm_ahb.c` – the whole library in one file

### Dependencies

    pkg install clang make libdrm

`libdrm` is only needed for the headers (`xf86drm.h`, `drm.h`, ...).

### Build

    make drm               # build/libdrm.so.2

### Usage

    LD_PRELOAD=$PWD/build/libdrm.so.2 ./your_app

Preloading is required: the library intercepts `open`, `close`, `dup`,
`fcntl`, `stat` and `mmap` so that `/dev/dri/*` nodes resolve to fake
devices.

### Environment variables

| Variable | Effect |
|---|---|
| `DRM_AHB_MODE=WxH@R` | Display mode (default: detected from X, else `1080x2400@60`) |
| `DRM_AHB_DRIVER=<name>` | Driver name from `drmGetVersion` (default `ahb`) |
| `DRM_AHB_NODE=card9,renderD199` | Only these nodes are fake; others stay real |
| `DRM_AHB_SINK=<name>` | Load `libdrm_ahb_<name>.so`, which displays flipped frames |
| `DRM_AHB_SINK_LIB=<path>` | Full path of the sink library |
| `DRM_AHB_DEBUG=1` | Debug logging |

### How it works

- **Fake devices:** opening a `/dev/dri/card*` or `renderD*` path returns an
  `eventfd` registered as a DRM node. Calls on other fds go to the real libc.
- **Buffers:** dumb buffers are allocated as `AHardwareBuffer`s with CPU and
  GPU usage. `mmap` on a dumb buffer locks the AHB and returns its address.
  Buffers from `libgbm` register via `drm_ahb_register`, keyed by
  `gbm_bo_get_handle()`.
- **PRIME:** handle to fd duplicates the dmabuf fd from the native handle;
  fd to handle matches by inode, so only our own buffers can be imported.
- **KMS:** one CRTC, encoder, connector and primary plane, with legacy
  (`SetCrtc`, `PageFlip`) and atomic (`AtomicCommit`, properties, blobs)
  paths. Flip events are delivered through the eventfd.
- **Presenting:** a flip calls a *sink*, a function that shows the buffer
  (see `DRM_AHB_SINK`).
- **Enumeration:** `drmGetDevices2` and related calls report one platform
  device, so wlroots, Mesa and weston can find it.

### Limitations

- One CRTC, one connector, one plane; no overlay or cursor planes.
- Sync objects return `ENOSYS` and the sync-object capability is off.
- Importing foreign dmabufs is not supported.
- Dumb buffers are RGBA8888, RGB565 or R8 only.

## VA-API driver

Path: `API/dri`

A VA-API driver (`ahb_drv_video.so`) that decodes video with Android's
`AMediaCodec` and stores frames in `AHardwareBuffer` surfaces. It lets
VA-API applications (mpv, ffmpeg, ...) use the phone's hardware decoder.

### Layout

- `Scripts/ahb_drv_video.c` – VA-API entry point, configs, surfaces,
  contexts, buffers, decode pipeline
- `Include/ahb_images.inc` – NV12 images (`vaCreateImage`, `vaGetImage`, `vaPutImage`)
- `Include/ahb_mc.inc` – AMediaCodec backend and bitstream packetizers

### Dependencies

    pkg install clang make libva

`libva` is only needed for the headers. `libmediandk.so` is loaded from
`/system/lib64` at runtime.

### Build

    make dri               # build/ahb_drv_video.so

### Usage

    LIBVA_DRIVER_NAME=ahb LIBVA_DRIVERS_PATH=$PWD/build vainfo

### Environment variables

| Variable | Effect |
|---|---|
| `AHB_VA_PROFILES=h264,vp8,vp9,hevc,av1\|all\|default` | Profiles to expose (default: the ready ones) |
| `AHB_VA_DEBUG=1` | Debug logging |
| `AHB_VA_SYNC_MS=500` | Maximum wait in `vaSyncSurface` |
| `AHB_VA_LAYOUT=i420` | Force planar codec output (default: from the codec color format) |
| `AHB_VA_H264_LEVEL=51` | `level_idc` in the synthesized H.264 SPS |
| `AHB_VA_H264_REORDER=0` | `max_num_reorder_frames` in the SPS (0 = output as soon as possible) |

### How it works

- **Surfaces:** each surface is an NV12 `AHardwareBuffer`. Frames are read
  and written with `AHardwareBuffer_lockPlanes`, using the real pixel and
  row strides, so both NV12 and NV21 layouts work.
- **Decode flow:** `vaCreateContext` starts a codec, `vaEndPicture`
  packetizes the render buffers into one access unit and queues it with the
  target surface id as the timestamp, and `vaSyncSurface` drains the codec
  until that surface has been written.
- **H.264:** VA-API does not carry the SPS and PPS, so they are
  synthesized from the picture parameters and sent as Annex B before
  keyframes and whenever they change. The SPS requests low output delay.
- **VP8 / VP9:** the frame is passed through unchanged. Hidden frames are
  detected so they do not wait for an output.
- **Locking:** `mc_mu` is taken before `mu`, never the reverse.

### Limitations

- Profiles: H.264 (Constrained Baseline, Main, High), VP8, VP9 Profile 0.
  HEVC cannot be reconstructed from VA-API data; AV1 is software-only on
  the test device.
- Codec names are MediaTek-specific (`c2.mtk.*`).
- No `vaDeriveImage` or surface export: frames reach the application
  through `vaGetImage` (CPU copy).
- Custom H.264 scaling lists are not forwarded.
- Fixed limits: 256 surfaces, 16 contexts, up to 8192x8192.

## Third-party code

- `src/libtess2` – libtess2, SGI Free Software License B (see
  `src/libtess2/LICENSE.txt`). Used by GLU and OpenVG.
- `src/OpenVG-Registry` – Khronos OpenVG headers (1.0.1 and 1.1), copied to
  `API/VG/include/VG`. See the license notice in the headers.
- `src/glfw` – GLFW headers, zlib/libpng license (see
  `src/glfw/LICENSE.md`).
- `src/bcdec` – [bcdec](https://github.com/iOrange/bcdec) by iOrange, BC1-BC7
  texture decoder, used by the OpenGL shim for S3TC/RGTC/BPTC decoding.
  Dual-licensed: MIT or Public Domain/Unlicense (see `src/bcdec/LICENSE`).
- [SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross) – not bundled;
  linked from the system package by the OpenGL shim for SPIR-V → GLSL ES
  conversion. See its repository for the license.
- [vkd3d](https://gitlab.winehq.org/wine/vkd3d) – `vkd3d-shader`, LGPL-2.1+. Not
  bundled: only the headers in `src/vkd3d/Include` are used at build time, and
  the library is linked dynamically by `libd3dc10.so`. Keep it as a separate
  shared library so that it can be replaced.
  For build instructions, see [vkd3d build](#build-vkd3d-shader-from-source).
- `src/mingw-w64` – mingw-w64 headers (`dxgiformat.h`), used for DXGI format
  values. See the license notices in the headers.

## Architecture

Follow a frame from the application to the display. The desktop GL column
shows the compatibility paths available to applications such as Blender.
Native GLES and Vulkan bypass desktop GL translation. GPU layout and
scheduling vary by Mali generation.

```text
+============================================================================+
|                                                                            |
|                       M A L I   T E R M U X   W S I                        |
|                                                                            |
|               Desktop graphics on Android's native Mali GPU                |
|                                                                            |
+============================================================================+
                                      |
             +------------------------+-------------------------+
             |                        |                         |
             v                        v                         v
    +-----------------+      +-----------------+       +-----------------+
    |     Blender     |      |    Minecraft    |       |     Firefox     |
    |      EEVEE      |      |      Games      |       |     KDE / Qt    |
    +-----------------+      +-----------------+       +-----------------+
             +------------------------+-------------------------+
                                      |
                                      v
+============================================================================+
|                           APPLICATION INTERFACES                           |
|                                                                            |
|    OpenGL    GLX    EGL    GLES    Vulkan    WGL    GLFW    GLU    GLUT    |
+============================================================================+
             |                          |                        |
             v                          v                        v
+-------------------------+   +-------------------+  +-----------------------+
|        DESKTOP GL       |   |    NATIVE GLES    |  |         VULKAN        |
|        libGL.so.1       |   |   libGLESv2.so.2  |  |     libvulkan.so.1    |
|                         |   |                   |  |                       |
|  Desktop API emulation  |   |   API forwarding  |  |   Vendor HAL loader   |
|       GLX over EGL      |   |  Symbol dispatch  |  |    Surface creation   |
|    Extension handling   |   | GLES entry points |  |   Swapchain handling  |
|      State tracking     |   |   Direct X11 WSI  |  |    External memory    |
+-------------------------+   +-------------------+  +-----------------------+
             |                          |                        |
             v                          v                        v
+---------------------------------+     |            +-----------------------+
|        SHADER TRANSLATION       |     |            |    VULKAN DISPATCH    |
|                                 |     |            |                       |
|           Desktop GLSL          |     |            |  AArch64 trampolines  |
|                |                |     |            |     Device queues     |
|                v                |     |            |    Synchronization    |
|             glslang             |     |            |   Queue presentation  |
|                |                |     |            +-----------------------+
|                v                |     |                        |
|              SPIR-V             |     |                        |
|                |                |     |                        |
|                v                |     |                        |
|      SPIRV-Tools optimizer      |     |                        |
|                |                |     |                        |
|                v                |     |                        |
|           SPIRV-Cross           |     |                        |
|                |                |     |                        |
|                v                |     |                        |
|          GLSL ES / ESSL         |     |                        |
|                                 |     |                        |
|   Direct GLSL translation path  |     |                        |
|  Shader cache and driver fixes  |     |                        |
+---------------------------------+     |                        |
                 |                      +------------+           |
                 v                                   |           |
+------------------------------------------------+   |           |
|             DESKTOP COMPATIBILITY              |   |           |
|                                                |   |           |
|                COMPUTE SHADERS                 |   |           |
|  +------------------------------------------+  |   |           |
|  | Workgroup virtualization                 |  |   |           |
|  | 1024 logical invocations -> 4 x 256      |  |   |           |
|  | Recursive barrier-aware rewriting        |  |   |           |
|  | Virtual invocation IDs                   |  |   |           |
|  | Per-invocation local storage             |  |   |           |
|  +------------------------------------------+  |   |           |
|                                                |   |           |
|              MEMORY AND RESOURCES              |   |           |
|  +------------------------------------------+  |   |           |
|  | Vertex SSBO reads -> buffer textures     |  |   |           |
|  | 256-entry cache with LRU eviction        |  |   |           |
|  | Binding and buffer offset tracking       |  |   |           |
|  | Image bindings and atomics               |  |   |           |
|  +------------------------------------------+  |   |           |
|                                                |   |           |
|               GRAPHICS PIPELINE                |   |           |
|  +------------------------------------------+  |   |           |
|  | Multiple render target emulation         |  |   |           |
|  | Masked replay across viewports           |  |   |           |
|  | Geometry shader transformations          |  |   |           |
|  | Base vertex and base instance            |  |   |           |
|  | Indirect draws and instancing            |  |   |           |
|  | Clip control and coordinate conversion   |  |   |           |
|  | Direct State Access emulation            |  |   |           |
|  | Legacy fixed-function support            |  |   |           |
|  +------------------------------------------+  |   |           |
|                                                |   |           |
|              TEXTURES AND FORMATS              |   |           |
|  +------------------------------------------+  |   |           |
|  | 1D textures -> single-row 2D textures    |  |   |           |
|  | S3TC / RGTC / BPTC texture handling      |  |   |           |
|  | GPU decoding and CPU fallback            |  |   |           |
|  | Format and channel conversion            |  |   |           |
|  +------------------------------------------+  |   |           |
|                                                |   |           |
|               DRIVER WORKAROUNDS               |   |           |
|  +------------------------------------------+  |   |           |
|  | GLSL type and precision corrections      |  |   |           |
|  | Mali compiler bitmask workarounds        |  |   |           |
|  | Shader compilation retries               |  |   |           |
|  | Device-specific fixes                    |  |   |           |
|  +------------------------------------------+  |   |           |
+------------------------------------------------+   |           |
                        |                  +---------+           |
                        v                  v                     |
+-------------------------------------------------+              |
|                EGL / GLES BRIDGE                |              |
|                                                 |              |
|   Context management       Surface management   |              |
|  Framebuffer handling     Native buffer import  |              |
|  GLX translation          Extension resolution  |              |
|  AArch64 trampolines      Dynamic symbol lookup |              |
+-------------------------------------------------+              |
                        |                                        |
                        +-------------+--------------------------+
                                      |
                                      v
+============================================================================+
|                        ANDROID NATIVE DRIVER ACCESS                        |
|                                                                            |
|          Bionic linker  /  SP-HAL namespace  /  Vendor libraries           |
+============================================================================+
                   |                                      |
                   v                                      v
    +-----------------------------+        +-----------------------------+
    |     Arm Mali EGL / GLES     |        |       Arm Mali Vulkan       |
    |                             |        |                             |
    |     Native ESSL compiler    |        |    Native SPIR-V compiler   |
    |     Register allocation     |        |     Pipeline compilation    |
    |    Instruction scheduling   |        |       Command buffers       |
    |    GPU resource handling    |        |       Queue submission      |
    +-----------------------------+        +-----------------------------+
                   +------------------+-------------------+
                                      |
                                      v
+============================================================================+
|                            ANDROID LINUX KERNEL                            |
|                                                                            |
|         Mali kbase driver  /  GPU scheduling  /  Memory management         |
+============================================================================+
                                      |
                                      v
+============================================================================+
|                 ARM MALI GPU  /  Simplified hardware view                  |
|                                                                            |
|    +------------------------------------------------------------------+    |
|    |              Job Manager or Command Stream Frontend              |    |
|    +------------------------------------------------------------------+    |
|                                     |                                      |
|             +-----------------------+-----------------------+              |
|             v                       v                       v              |
|   +-------------------+   +-------------------+   +-------------------+    |
|   |   Shader Core 0   |   |   Shader Core 1   |   |   Shader Core N   |    |
|   |                   |   |                   |   |                   |    |
|   | Execution engines |   | Execution engines |   | Execution engines |    |
|   |    Texture unit   |   |    Texture unit   |   |    Texture unit   |    |
|   |    Load / store   |   |    Load / store   |   |    Load / store   |    |
|   |   Rasterization   |   |   Rasterization   |   |   Rasterization   |    |
|   |   Depth / blend   |   |   Depth / blend   |   |   Depth / blend   |    |
|   |    Tile storage   |   |    Tile storage   |   |    Tile storage   |    |
|   +-------------------+   +-------------------+   +-------------------+    |
|             |                       |                       |              |
|             +-----------------------+-----------------------+              |
|                                     |                                      |
|   +-------------------+   +-------------------+   +-------------------+    |
|   |       Tiler       |   |  Shared L2 cache  |   |        MMU        |    |
|   +-------------------+   +-------------------+   +-------------------+    |
+============================================================================+
                                      |
                                      v
+============================================================================+
|                           UNIFIED SYSTEM MEMORY                            |
|                                                                            |
|    Geometry    Textures    SSBOs    UBOs    Shadow maps    Framebuffers    |
|                                                                            |
|                  AHardwareBuffer  /  dma-buf  /  EGLImage                  |
+============================================================================+
                                      |
                                      v
+============================================================================+
|                         WINDOW SYSTEM INTEGRATION                          |
|                                                                            |
|                   GPU flip / swizzle / resolve as needed                   |
|                                     |                                      |
|               Shared buffer handles for windowed fast paths                |
|             +-----------------------+-----------------------+              |
|             v                       v                       v              |
|   +-------------------+   +-------------------+   +-------------------+    |
|   |     X11 / XCB     |   |      WAYLAND      |   |      HEADLESS     |    |
|   |                   |   |                   |   |                   |    |
|   |    DRI3 import    |   |    linux-dmabuf   |   |      Pbuffers     |    |
|   |       Pixmap      |   |     wl_buffer     |   |    Surfaceless    |    |
|   |      Present      |   |   Surface commit  |   |   Offscreen FBO   |    |
|   |     IdleNotify    |   |   Buffer release  |   |    Image output   |    |
|   +-------------------+   +-------------------+   +-------------------+    |
|             +-----------+-----------+                                      |
|                         |                                                  |
|                         v                                                  |
|             Zero CPU-copy fast path                                        |
|             CPU copy fallback                                              |
+============================================================================+
                          |
                          v
           +-----------------------------+
           |     Android display path    |
           |     SurfaceFlinger / HWC    |
           +-----------------------------+
                          |
                          v
                   +-------------+
                   |   DISPLAY   |
                   +-------------+

+============================================================================+
|                           ADDITIONAL API BRIDGES                           |
|                                                                            |
|    OpenCL    ----->  Native Mali OpenCL driver                             |
|    OpenVG    ----->  GLES shader-based vector rendering                    |
|    D3D10     ----->  DXBC -> SPIR-V -> GLSL ES (experimental C API)        |
|    GBM       ----->  Android Hardware Buffers                              |
|    DRM/KMS   ----->  Userspace display emulation                           |
|    VA-API    ----->  Android MediaCodec                                    |
|                                                                            |
+============================================================================+
```

**Zero-copy presentation** means the display server can read the shared
buffer without a CPU copy of the pixels. The GL path can still use a GPU
pass on swap. When sharing is unavailable, Vulkan can fall back to CPU
copies. Headless rendering skips the display server entirely.

The diagram groups the main paths. Shader workarounds depend on the program
and driver. See [OpenGL](#opengl), [EGL](#egl) and [Vulkan](#vulkan) for
the supported features and limitations.
