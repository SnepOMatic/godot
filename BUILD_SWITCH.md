# Building Godot for Nintendo Switch (homebrew)

This document covers building the Switch port from a clean checkout.
Branches: `4.7.x` (Godot 4.7 port).

## Prerequisites

- **Docker Desktop** (Windows/macOS/Linux). The toolchain runs in a container,
  so you do not need devkitPro installed on the host.
- A checkout of this repo. On Windows the examples assume `C:\Source\godot-switch`.

## Scripted (recommended)

From the repo root:

```
./scripts/switch-build.sh
```

First run builds a `godot-switch-build` Docker image with scons and the
`switch-mesa` portlibs baked in (one-time, a few minutes). Every run after
that reuses the image and just compiles.

Pass scons arguments through directly:

```
./scripts/switch-build.sh target=template_release   # release build
./scripts/switch-build.sh -j8                       # limit parallelism (because my PC crashes at full throttle!)
./scripts/switch-build.sh shell                     # interactive container shell
```

Output lands in `bin/`:
- `bin/godot.switch.template_debug.arm64` - the ELF
- `bin/switch_template_debug.nro` - the runnable NRO (built by the SCsub)

The build that ships as `godot4_loader.nro` is the release template with the
deko3d renderer and C# (see the next sections):

```
./scripts/switch-build.sh target=template_release deko3d=yes \
    module_mono_enabled=yes mono_nx_root=../mono-nx
```

## deko3d renderer (`deko3d=yes`)

The native renderer needs devkitPro's `deko3d` library (part of libnx's
`switch-dev` group; `dkp-pacman -S deko3d` if missing) and the **uam** shader
compiler, which is built from source with the engine. uam's generated parser
and IR sources come from bison, flex and Python's mako (all in the Docker
image); create them once, and again after updating `thirdparty/uam`:

```
bash drivers/deko3d/uam_generate.sh
```

`deko3d_debug=yes` links deko3d's validating debug library and writes its
errors to `sdmc:/godot/deko3d_errors.txt` (slower; for diagnosis).

## C# / .NET (`module_mono_enabled=yes`)

C# uses [exelix11/mono-nx](https://github.com/exelix11/mono-nx)'s statically
linked Mono runtime. Clone it next to this repo and extract its prebuilt SDK
in the clone's root:

```
git clone --branch rel-3 https://github.com/exelix11/mono-nx ../mono-nx
curl -LO https://github.com/exelix11/mono-nx/releases/download/rel-3/mono-nx-sdk-linux-x64.zip
unzip mono-nx-sdk-linux-x64.zip -d ../mono-nx      # dotnet_runtime/artifacts + icu
```

Then build with `module_mono_enabled=yes mono_nx_root=../mono-nx`. The SDK
only reliably links with the toolchain it was built with:
`devkitpro/devkita64:20260219` for `rel-3` (the image mono-nx's Dockerfile
pins). The .NET framework files the game needs at run time go in
`sdmc:/switch/godot4/dotnet/` (mono-nx's `sd_files` release).

## Other ways to build

- **engine-picker** (due for release soon): its `build_engines.sh godot4`
  builds this exact configuration in WSL (devkitPro installed natively) and
  copies the result to `dist/engines/godot4_loader.nro`.
- **GitHub Actions**: every push builds the C# deko3d release template
  ([`.github/workflows/switch_builds.yml`](.github/workflows/switch_builds.yml));
  the `.nro` is attached to the run as an artifact. Use it as a reference for a
  clean, scripted build.

## Manual steps

```
docker run --rm -it -v D:\Source\godot-switch:/godot-switch devkitpro/devkita64 bash
```

Inside the container (each fresh container needs these - the image is not
persisted when using `--rm`):

```
apt-get update && apt-get install -y scons
apt-get update && apt-get install -y bison flex python3-mako   # deko3d=yes (uam)
dkp-pacman -Sy --noconfirm switch-mesa switch-libdrm_nouveau
cd /godot-switch
scons -j$(nproc) platform=switch
```

## Deploying / running

Over the network with nxlink (from the devkitPro tools, or the container):

```
nxlink -a <switch-ip> -s bin/switch_template_debug.nro --args "--verbose"
```

Or copy the `.nro` to `/switch/` on the SD card and launch from hbmenu.

### Runtime flags (pass via `--args`)

The engine-picker sets most of these from its per-game settings.

| Flag | Effect |
|------|--------|
| `--main-pack <path>` | Load a specific `.pck`, `.zip` or Android `.apk` export |
| `--rendering-driver deko3d --rendering-method mobile` | Native deko3d renderer (what the picker uses by default) |
| `--rendering-driver opengl3 --rendering-method gl_compatibility` | OpenGL over switch-mesa (picker: hold **L** when launching) |
| `--verbose` | Verbose engine logging (forced on in debug templates) |
| `--switch-perf` | Frame-cost breakdown every 5s (GPU MHz, process/physics ms, draw calls, node/object counts, VRAM) |
| `--switch-os-name=<Name>` | Identity reported via `OS.get_name()` (`Android`, `Windows`, `macOS`, `Linux`, `iOS`). Default `Switch`. `OS.has_feature("switch")` is always true. |
| `--switch-clocks=boost` | Opt into boost-profile clocks (CPU 1785 / GPU 768 docked, 460 handheld), re-applied on dock/undock. Off by default - engine uses system clocks like a normal title. |
| `--switch-render-scale=<0.5-1.0>` | 3D scene rendered at this fraction of the resolution and upscaled; 2D/UI stays sharp |
| `--switch-physics=<ticks>` | Physics ticks per second, with at most 3 physics steps per rendered frame |
| `--switch-quality=<list>` | Comma-separated overrides: `msaa:N` (0 off, 1 2x, 2 4x), `ssaa:N` (0 off, 1 FXAA, 2 SMAA), `glow:0`, `shadows:N` (soft-shadow quality, 0 hard), ... |
| `--switch-setting=<setting>=<value>` | Override any project setting at startup |
| `--switch-shaders=lazy\|upfront` | deko3d material shaders: compile each variant on first use (default) or all at load |
| `--switch-dksh=<path>` | Baked DKSH shader cache for this game (skips on-device compiling) |
| `--switch-buttons=labels\|positional` | Switch A = Godot's A (default), or by position (Switch B = A, SDL-style) |
| `--switch-keymap=<file>` | Joypad -> keyboard keymap for keyboard-only games |
| `--switch-dotnet` | C# game: reserves the .NET managed heap at startup |
| `--switch-debug-draw=<mode>` | Root viewport debug draw (`unshaded`, `lighting`, `overdraw`, `wireframe`, `normal`) |
| `--switch-env=NAME=value` | Set an environment variable read by the drivers (diagnosis switches) |

Files on the SD card: logs in `sdmc:/godot/logs/`, crash details in
`sdmc:/godot/crash_godot4.txt`, specialized-shader cache in
`sdmc:/switch/godot4/spec/`. Creating `sdmc:/switch/exit_request` makes the
running game shut down as for HOME -> Close.

## Packaging a game

Build a `.pck` from a project directory without the editor:

```
python3 scripts/make_pck.py <project_dir> <out.pck>       # v2 (Godot 4.x)
python3 scripts/make_pck.py --v1 <project_dir> <out.pck>  # v1 (Godot 3.x)
```

Fused builds (engine + game.pck in romfs) auto-load `romfs:/game.pck` on boot.

`scripts/apk_to_pck.py` turns an Android export into a `.pck`, though the engine
can also run the `.apk` directly with `--main-pack`.

## Notes

- The `switch-build.sh` image bakes in `switch-mesa`; a bare
  `devkitpro/devkita64` container fails to link the GL driver without it.
- Scenes saved by Godot 4.0-4.3 store an old meaning of signal flag 16; the
  binary scene loader (`core/io/resource_format_binary.cpp`) clears it so their
  signals don't get an extra argument under 4.4+.
