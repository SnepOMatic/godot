# deko3d rendering driver (scaffold)

Experimental, work-in-progress `RenderingDeviceDriver` backend for the Nintendo
Switch (Horizon / libnx), built on devkitPro's low-level **deko3d** GPU API. This
is **Option B** from `PORTING_GODOT4_SWITCH.md`: the native, Tegra-first
alternative to the shipping GL Compatibility renderer that runs over
switch-mesa/nouveau.

## Status: RD bring-up plumbing in place — does not render yet

`deko3d=yes` now defines `RD_ENABLED` and `DisplayServerSwitch` performs the full
RenderingDevice bring-up when the `deko3d` driver is selected: create the
context, create the main-window surface, instantiate `RenderingDevice`, call
`screen_create`, and `RendererCompositorRD::make_current()`.

The driver implements the plumbing `RenderingDevice::initialize()` and the frame
loop touch: device acquisition, command queues (`dk::Queue`), command pools/
buffers (`dk::CmdBuf` + `dk::MemBlock`), fences and semaphores (`DkFence`),
buffer create/map (`dk::MemBlock`), and a double-buffered swap chain over the
default `NWindow` (`dk::Swapchain`, acquire/present).

**Expected runtime behavior:** initialization proceeds through the
queue/command/swapchain layer and then **fails at shader creation** —
`shader_create_from_container()` returns null because the SPIR-V → GLSL → DKSH
(`uam`) path does not exist yet. That is the current, known stopping point. All
resource creators below the swap chain (textures, samplers, pipelines, uniform
sets, render passes) are still stubs.

> The queue/command/swapchain code is a first cut written against the deko3d C++
> API and has **not been validated on hardware**; expect fixups on the exact
> `dk::SwapchainMaker` / `acquireImage` / present usage.

The remaining entry points are inert:

- Resource creators (`buffer_create`, `texture_create`, `shader_create_*`,
  pipelines, …) return a null id and log once via `DEKO3D_TODO()`.
- Command recorders (`command_render_draw`, barriers, copies, …) are silent
  no-ops.
- Queries (`limit_get`, `has_feature`, capabilities) return conservative
  defaults (mostly 0 / false).

`RenderingContextDriverDeko3d::initialize()` really does create a `dk::Device`,
so the object graph is genuine; there is just no swapchain, no present, and no
GPU work.

The default renderer on Switch remains the GL Compatibility backend. Selecting
`deko3d` (see below) currently warns and falls back to `opengl3`.

## Building

Off by default. Enable with the platform flag:

```
scons platform=switch target=template_release deko3d=yes
```

This defines `DEKO3D_ENABLED`, compiles `drivers/deko3d/`, and links
`libdeko3d` (release) / `libdeko3dd` (debug), which ship with libnx. Without the
flag, none of this code is compiled and the build is unchanged.

## Files

| File | Role |
|---|---|
| `rendering_context_driver_deko3d.{h,cpp}` | Owns the single `dk::Device`; creates device drivers; manages the (one) native-window surface. |
| `rendering_device_driver_deko3d.{h,cpp}` | The `RenderingDeviceDriver` itself — all ~130 entry points, stubbed. |
| `rendering_shader_container_deko3d.{h,cpp}` | Minimal shader-container format so `get_shader_container_format()` has something concrete to return. |
| `SCsub` | Adds the sources when `deko3d=yes`. |

## Why this is hard (the real work ahead)

deko3d is an explicit, Vulkan-like API but with two Tegra-specific traits that
Godot's RD abstraction does not assume:

1. **No SPIR-V.** RenderingDevice hands drivers SPIR-V. deko3d consumes DKSH
   modules produced by `uam` (devkitPro's shader compiler) from GLSL, or raw NV
   assembly. A shader path must transpile SPIR-V → GLSL (SPIRV-Cross) and invoke
   `uam`, or go SPIR-V → NV asm. This is the single biggest task and blocks all
   rendering — see `rendering_shader_container_deko3d.cpp`.
2. **Manual memory & tiling.** deko3d exposes memory blocks (`dk::MemBlock`) and
   block-linear tiling directly; the driver owns all allocation, image layout,
   and barrier bookkeeping that a desktop driver would hide.

`Capabilities::device_family` is reported as `DEVICE_UNKNOWN` on purpose: RD
special-cases the Vulkan/D3D12/Metal enum/struct layouts, and deko3d matches
none of them. The backend must answer `api_trait_get()` / `has_feature()` /
`limit_get()` from the GM20B's real capabilities rather than borrow another
family's assumptions.

## Suggested implementation order

1. **Shaders.** SPIR-V → GLSL → DKSH via SPIRV-Cross + `uam`; wire
   `shader_create_from_container` and the container format. Nothing draws until
   this exists.
2. **Memory + buffers.** `dk::MemBlock` pools; implement `buffer_*` and the
   `buffer_map`/persistent-map paths.
3. **Textures + samplers.** Block-linear images, views, copyable layout, format
   support tables.
4. **Command submission.** `dk::CmdBuf`/`dk::Queue`, fences, semaphores; command
   pool/buffer lifecycle.
5. **Swapchain + present.** `dk::Swapchain` over the default `NWindow`; then wire
   `DisplayServerSwitch` RD bring-up (context init, `window_create`,
   `RenderingDevice` instantiation, present loop) and drop the fallback in the
   constructor.
6. **Pipelines + render passes**, then **compute**. Raytracing is N/A (no RT
   hardware on Tegra X1).
7. **Limits/traits/queries** from real GM20B values.

## Caveats

Not yet compiled against a devkitPro + deko3d toolchain in this environment; the
scaffold is structured against the in-tree `rendering_device_driver.h` /
`rendering_context_driver.h` interfaces. Expect minor fixups on first real build
(e.g. exact `dk::DeviceMaker` usage).
