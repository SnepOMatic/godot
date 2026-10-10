# deko3d backend for Godot 3.6 (Switch) — porting plan

Godot 3 has no RenderingDevice layer: the GL drivers *are* the VisualServer
backends (`Rasterizer` → `RasterizerStorage` / `RasterizerCanvas` /
`RasterizerScene`, see `servers/visual/rasterizer.h`). So the Godot 4 deko3d
`RenderingDeviceDriver` can't be dropped in. This port is a new **rasterizer**
modelled on `drivers/gles3`, reusing the deko3d plumbing proven in the Godot 4
driver (`../godot-switch/drivers/deko3d`).

Decision: **2D first, shaders compiled on-device with uam** (no bake step).

## Layout

```
drivers/deko3d/
  deko3d_device.{h,cpp}        device/queue, debug callback -> sdmc:/godot/deko3d_errors.txt
  deko3d_memory.{h,cpp}        32 MB pooled sub-allocator (buffer/image/code), deferred
                               release after N presents   [from Godot 4 driver]
  deko3d_descriptors.{h,cpp}   image/sampler descriptor pools, lazy slots, deferred free
  deko3d_ring.{h,cpp}          per-frame upload ring (UBOs, loose uniforms, dynamic VBs)
  shader_deko3d.{h,cpp}        ShaderGLES3 equivalent: variants (#defines) + user code,
                               GLSL rewrite for uam, on-device compile, SD cache
  rasterizer_deko3d.{h,cpp}    Rasterizer: begin/end frame, blit to swapchain, present
  rasterizer_storage_deko3d.*  textures, render targets, shaders/materials, 2D meshes,
                               multimesh, polygons, lights/occluders (2D subset first)
  rasterizer_canvas_deko3d.*   port of rasterizer_canvas(_base)_gles3 incl. batching
  rasterizer_scene_deko3d.*    stub (no 3D) until milestone 4
  shaders/*.glsl               GLES3 shaders, adapted (see "GLSL for uam")
thirdparty/uam/                uam compiler sources (mesa GLSL + TGSI + nv50_ir),
                               pre-generated parser/codegen outputs, SCons build
```

`platform/switch`: `deko3d=yes` build option; `--video-driver Deko3D` (plus a
`OS::VIDEO_DRIVER_DEKO3D` entry) selects it in `OS_Switch::initialize`, GL stays
the default/fallback. `DkImage` swapchain replaces EGL when deko3d is active.

## On-device shader compilation (uam)

uam is mesa's GLSL front end + TGSI + nouveau `nv50_ir` → Maxwell code, wrapped
into DKSH. It is plain C/C++ with no OS dependencies, so it can be cross-built
for `aarch64-none-elf`:

1. Vendor `devkitPro/uam` into `thirdparty/uam` (GitHub is not reachable from
   the build sandbox — clone it locally).
2. Run its meson build once on PC to produce the generated sources (glsl
   lexer/parser via flex/bison, `ir_expression_operation*.h`, nir/util
   generators), commit those, and build everything else with SCons.
3. Expose `uam_compile(stage, glsl, &dksh, &size, &log)`; strip the CLI.
4. Cache: `sdmc:/godot/shadercache/<sha1(stage+glsl)>.dksh`. First run of a
   variant compiles (expect tens of ms per shader), later runs load from SD.
5. Same library can later give the Godot 4 driver a runtime fallback for
   unbaked games.

## GLSL for uam

GLES3 shaders already annotate what's needed:

| GLES3 source                         | deko3d rewrite                                   |
|--------------------------------------|--------------------------------------------------|
| `#version 330` / `300 es`            | `#version 460`                                   |
| `layout(std140) uniform X { //ubo:N` | `layout(std140, binding = N) uniform X {`        |
| `uniform sampler2D t; // texunit:N`  | `layout(binding = N') uniform sampler2D t;` (negative units remapped from the top) |
| loose `uniform mat4 m;` etc.         | gathered into `layout(std140, binding = 15) uniform _DkLoose { ... }`; `ShaderDeko3d::set_uniform` writes a CPU shadow that is uploaded to the frame ring per draw |
| attribute `layout(location = N)`     | kept (≤ 15 fits uam's limit)                     |
| precision qualifiers                 | accepted by mesa, kept                           |
| `gl_VertexID` / `gl_InstanceID`      | supported natively by uam in GLSL 460            |

Known uam caveat from the Godot 4 port: partial texture fetch register clobber
→ apply the same `_dk_tex4` wrap the baker uses.

## GL → deko3d mapping (canvas)

* `glBindTexture` → image+sampler descriptor slots → `dkCmdBufBindTextures`
* UBOs (`CanvasItemData`, `LightData`, `UniformData`) → ring allocations
  + `dkCmdBufBindUniformBuffer`
* Batching VB/IB (`batch_vertex_*`) → frame ring + `dkCmdBufBindVtxBuffer`
* Blend modes → `dk::BlendState` / `dk::ColorWriteState`
* Render targets / back-buffer copies → `dkCmdBufBindRenderTargets`,
  `dkCmdBufBlitImage` (+ barrier, as learned in Godot 4: full barrier +
  image/L2 invalidate before sampling a just-rendered target)
* Y orientation: viewport swizzle NegativeY (deko3d 0.5.0 has no Y-down flag)

## Milestones

1. **Bring-up**: build option, device/swapchain, clear-colour present, uam
   library linked and compiling a trivial shader on device.
2. **2D core**: textures, `canvas.glsl` rects/polys/ninepatch, batching,
   blending, render targets (Viewport), text. Target: a simple 2D game menu.
3. **2D complete**: custom CanvasItem shaders (ShaderCompilerGLES3 output →
   rewrite → uam), lights/shadows, back-buffer copy, particles (CPU), skeletons.
4. **3D**: scene/storage 3D subset (port of the GLES3 3D path) — later.
5. Release hygiene: diagnostics behind `DEBUG_ENABLED`, perf (barriers, ring
   sizing), compressed textures.

## 3D status (stage 3)

Done (untested on hardware until the first device run):

* Storage: meshes (all GLES3 vertex formats, split streams), multimesh,
  immediate, skeletons, lights, sky, lightmap capture energy, render-target
  depth (Z24S8, on demand). `rasterizer_storage_deko3d_mesh.cpp`,
  `rasterizer_storage_deko3d_light.cpp`.
* Spatial shaders: ShaderCompilerGLES3 output in a trimmed `scene.glsl` port
  (`deko3d_scene_glsl.h`); one uam program per vertex-format variant
  (`SCENE_VARIANT_*`), SD-cached like canvas shaders.
* Renderer (`rasterizer_scene_deko3d.cpp`): one forward pass into the
  viewport target: clear/colour/sky background, opaque list, transparent list
  (back to front), SCREEN_TEXTURE via the canvas back-buffer copy. Directional
  (4) + omni/spot (8 per object) lights, ambient (sky average for sky
  contribution), fog, tonemap + sRGB + adjustments per fragment, 2D lightmaps.
  GL clip space is adapted in the vertex shader (Y sign per target, z remap).

Not yet: shadow maps, blend shapes, reflection probes, GI probes, layered
lightmaps (only layer 0), DEPTH_TEXTURE, GPU particles, glow/DOF/SSAO/SSR,
cubemap/3D/array sampler uniforms (such shaders fall back to the default
material), MeshInstance2D/MultiMeshInstance2D in the canvas.

If meshes render inside out on hardware, flip DEKO3D_SCENE_SWAP_FRONT_FACE in
rasterizer_scene_deko3d.cpp.
