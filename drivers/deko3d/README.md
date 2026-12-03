# deko3d rendering driver

A `RenderingDeviceDriver` backend for the Nintendo Switch (Horizon / libnx), built
on devkitPro's low-level **deko3d** GPU API. It is the port's default renderer:
Godot's **Mobile** renderer runs on it for 2D and 3D, natively on the Tegra X1
(GM20B), instead of going through OpenGL on switch-mesa/nouveau. The GL
Compatibility renderer remains available as a fallback
(`--rendering-driver opengl3 --rendering-method gl_compatibility`).

## Status

Working, still in development. Commercial and itch.io games, 2D and 3D, run with
it. Implemented: device and queues, command buffers, fences and semaphores, the
swap chain and present, buffers and memory, textures (block-linear, including
the GPU's native ETC2/EAC and ASTC compressed formats) and samplers, render
passes, graphics and compute pipelines, uniform sets, and the shader path below.

Not implemented yet (they log `... is not implemented yet` once and do nothing):

- timestamp query pools (GPU profiling)
- indirect draws (`command_render_draw_indirect`, `..._indexed_indirect`,
  `..._indexed_indirect_count`) and secondary command buffers
- `command_clear_buffer`, `command_clear_depth_stencil_texture`,
  `command_render_clear_attachments`
- `texture_get_data` (GPU texture readback), `buffer_get_device_address`,
  `texture_create_from_extension`

Raytracing doesn't apply (no RT hardware on the Tegra X1).

## Shaders

deko3d has no SPIR-V. Godot's shaders go SPIR-V → GLSL (SPIRV-Cross) → DKSH, the
module format deko3d loads, compiled by **uam** (fincs' deko3d shader compiler:
Mesa's GLSL front end, TGSI and nouveau's nv50_ir), which is built into the engine
so shaders can be compiled on the console.

- **Baked caches.** A `<game>.pck.dksh` file (`--switch-dksh`, produced by the host
  bake path in `deko3d_shader_bake.cpp`) supplies precompiled modules, so nothing
  is compiled on the console.
- **On-device compiling.** Otherwise each shader variant is compiled when needed
  and cached on the SD card. Material shaders compile per variant on first use
  (default) or all at load (`--switch-shaders=upfront`); see
  `servers/rendering/renderer_rd/shader_rd.cpp`. A "Compiling shaders" badge
  shows while this happens.
- **Specialization.** uam has no specialization constants, so a baked module reads
  them from a uniform block and keeps every feature's code: about twice the code,
  heavy register spilling and a ~3× slower GPU frame. Each pipeline's values are
  therefore compiled in as `#define`s; the variants are shared by pipelines with
  equal values and cached in `sdmc:/switch/godot4/spec/` (`DEKO3D_SPECIALIZE=0`
  turns this off).

The first run through a game stutters while its shaders compile; later runs load
them from the cache.

## Files

| File | Role |
|---|---|
| `rendering_context_driver_deko3d.{h,cpp}` | Owns the single `dk::Device`; creates device drivers; manages the native-window surface. |
| `rendering_device_driver_deko3d.{h,cpp}` | The `RenderingDeviceDriver`: resources, command recording, pipelines, swap chain, specialization. |
| `rendering_shader_container_deko3d.{h,cpp}` | The shader-container format (DKSH modules plus reflection). |
| `rendering_shader_container_deko3d_baker.cpp` | On-device SPIR-V → GLSL → DKSH compilation for the container. |
| `deko3d_uam.{h,cpp}` | Thread-safe wrapper around the in-engine uam compiler (`thirdparty/uam`). |
| `deko3d_shader_bake.{h,cpp}` | Host-only bake path (desktop bake tool / Linux editor build) for `.dksh` caches. |
| `deko3d_status_overlay.{h,cpp}` | "Loading" screen at boot and the "Compiling shaders" badge. |
| `uam_generate.sh` | Generates uam's bison/flex/mako sources into `thirdparty/uam/generated/`. |
| `SCsub` | Adds the sources (and uam) when `deko3d=yes`. |

## Building

```
bash drivers/deko3d/uam_generate.sh     # once; needs bison, flex, python3-mako
scons platform=switch target=template_release deko3d=yes
```

This defines `DEKO3D_ENABLED` and `RD_ENABLED`, compiles this directory and uam,
and links `libdeko3d` (release) or, with `deko3d_debug=yes`, the validating
`libdeko3dd`. Without `deko3d=yes` none of this is compiled. See
[BUILD_SWITCH.md](../../BUILD_SWITCH.md) for the full build, including C#.

## Running

```
--rendering-driver deko3d --rendering-method mobile
```

(what the engine-picker passes by default).

## Troubleshooting

- `deko3d_debug=yes`: deko3d's debug library validates every call and writes
  errors to `sdmc:/godot/deko3d_errors.txt` (slow).
- Shaders that take uam a long time are saved to `sdmc:/godot/slow_shaders/`.
- `--switch-env=NAME=value` sets the driver's diagnosis switches (for example the
  `DEKO3D_UAM_*` compiler options, which also change the specialization cache key).
- `--switch-debug-draw=<mode>` (`unshaded`, `wireframe`, `overdraw`, ...) and
  `--switch-perf` help narrow down rendering and frame-time problems.
- `Capabilities::device_family` is `DEVICE_UNKNOWN` on purpose: RD special-cases
  the Vulkan/D3D12/Metal layouts and deko3d matches none of them, so limits and
  features are answered from the GM20B's real capabilities.
