# Godot 4 for Switch

A port of the Godot game engine (4.7.x) to the Nintendo Switch as homebrew, built
on devkitPro / switchbrew's libraries. See [README-original.md](README-original.md)
for Godot itself.

The aim is to run existing Godot games — including ones exported for Android or
desktop — on the console with little or no modification. It is normally used as
`godot4_loader.nro`, launched by the [engine-picker](#the-engine-picker) (due for
release soon) with a game's `.pck`.

## What it supports

### Games
- **Godot 4 games** exported as a `.pck` (`--main-pack`), from Godot 4.0 up to 4.7.
- **Android exports** (`.apk`), run as they are: the project is read straight from
  the APK.
- **Desktop exports**: the engine-picker extracts the `.pck` from a downloaded zip
  or from an executable with an embedded pack.
- **Browser (web) exports**: the engine-picker downloads their `index.pck`.
- **C# / .NET games** (`module_mono_enabled=yes`), through
  [mono-nx](https://github.com/exelix11/mono-nx)'s statically linked Mono runtime.
  The .NET framework files go in `sdmc:/switch/godot4/dotnet/`.

### Rendering
- **deko3d** (default): a native `RenderingDevice` backend on devkitPro's
  low-level GPU API, running Godot's **Mobile** renderer for 2D and 3D.
  Shaders go SPIR-V → GLSL (SPIRV-Cross) → DKSH (uam, compiled on the console).
- **OpenGL 3 / Compatibility** (`--rendering-driver opengl3 --rendering-method
  gl_compatibility`) over switch-mesa/nouveau. In the engine-picker, hold **L**
  while launching a game to use it.
- The engine-picker starts every game with the Mobile renderer, including projects
  set to Forward+.

### Shaders and caching
Compiling shaders on the console is slow, so results are cached on the SD card:
- **Material shaders** compile per variant on first use (default) or all at load
  (`--switch-shaders=upfront`, the picker's "Compile shaders" setting).
- **Specialized pipelines** (constants compiled in, ~3× faster on the GPU than the
  general shader) are built once and kept in `sdmc:/switch/godot4/spec/`.
- **Baked shader caches**: a `<game>.pck.dksh` next to the game (`--switch-dksh`)
  skips on-device compiling entirely.

The first run through a game stutters while its shaders compile; later runs load
them from the cache.

### Input
- Player 1 on handheld mode or the first connected controller (Joy-Cons / Pro
  Controller), as a standard Godot joypad.
- Button layout: by label (Switch A = Godot's A, the default) or by position
  (`--switch-buttons=positional`).
- Touch screen as `InputEventScreenTouch` / drag events.
- **Keymaps** for keyboard-only games: `<game>.pck.keymap` maps buttons and sticks
  to keyboard keys (`--switch-keymap`).

### Performance options
All are per game in the engine-picker's game settings, or as launch flags:
- **Boost clocks** (`--switch-clocks=boost`): performance-mode CPU/GPU clocks.
- **3D render scale** (`--switch-render-scale=0.5…1.0`): 3D drawn at a lower
  resolution and upscaled; 2D/UI stays sharp.
- **Physics rate** (`--switch-physics=N`): ticks per second, at most 3 physics steps
  per frame so slow games don't slow down further.
- **Quality overrides** (`--switch-quality=msaa:N,ssaa:N,…`,
  `--switch-setting=<project setting>=<value>`).

### Compatibility fixes
- **Scenes saved by Godot 4.0–4.3**: those versions stored `CONNECT_INHERITED` as
  flag 16, which Godot 4.4+ reads as `CONNECT_APPEND_SOURCE_OBJECT`, so every
  signal handler was called with one argument too many (buttons and triggers did
  nothing). The bit is cleared when such scenes load.
- Platform name: games that check `OS.get_name()` can be given a different one
  (`--switch-os-name=Android`, …) to take their mobile or desktop code paths.

### Diagnostics
- **Logs**: `sdmc:/godot/logs/godot4_<date>_<time>.txt` for every run.
- **Crashes**: `sdmc:/godot/crash_godot4.txt` (registers, backtrace offsets from
  the module base printed in the log).
- **Closing a game remotely**: create `sdmc:/switch/exit_request`; the engine
  checks about once a second and shuts down as for HOME → Close.
- `--switch-perf` (frame timing), `--switch-debug-draw=<mode>` (unshaded,
  wireframe, overdraw, …), `--switch-env=NAME=value` (driver diagnosis switches).
- deko3d driver errors: `sdmc:/godot/deko3d_errors.txt` with `deko3d_debug=yes`;
  shaders that take uam a long time are saved to `sdmc:/godot/slow_shaders/`.

## Known limitations
- The deko3d driver is still in development: some entry points are unimplemented
  (e.g. timestamp queries) and it has not been tested with every renderer feature.
- 3D-heavy games can be slow on the Tegra X1; render scale and boost clocks help.
- Shader compilation stutters on first runs (see above).
- Only player 1 is supported.

## Releases
No tagged releases yet. Every push builds the C# (Mono) Switch template on GitHub
Actions ([`switch_builds.yml`](.github/workflows/switch_builds.yml)); the `.nro`
is attached to the run as the `switch-template-release-mono` artifact (kept for 14
days). Only the Switch is built; the upstream platform workflows are kept for
merging but not run.

## The engine-picker
_Due for release soon._

`godot4_loader.nro` is normally started by the engine-picker homebrew, which lists
the Godot 4, Godot 3 and Ren'Py games on the SD card (`sdmc:/godot/`,
`sdmc:/renpy/`), passes the right flags and per-game settings, and can browse and
download games from itch.io.

## Quick start: run a game over nxlink

You need a Switch running homebrew (hbmenu), a PC on the same network with
devkitPro's `nxlink` (devkitPro tools, or `/opt/devkitpro/tools/bin/nxlink` in
WSL / the `devkitpro/devkita64` image), and:

1. **The engine**: `switch_template_release.mono.nro` from the latest
   [GitHub Actions](https://github.com/SnepOMatic/godot/actions) run (the `switch-template-release-mono`
   artifact), or `bin/` after building it yourself.
2. **A game**: copy its `.pck` (or Android `.apk`) to `sdmc:/godot/` on the SD
   card (over FTP, USB, or by taking the card out).
3. **On the Switch**: open hbmenu and press **Y** to start the netloader.
4. **On the PC**: send the engine with the game's path:

   ```
   nxlink -a <switch-ip> -s switch_template_release.mono.nro \
     --args '--main-pack "sdmc:/godot/My Game.pck" --rendering-driver deko3d --rendering-method mobile'
   ```

   - Everything for the engine goes in **one** `--args` string; quote paths that
     contain spaces (as above).
   - `-s` keeps the console output on your PC; leave it out to just launch.
   - The netloader shows the Switch's IP address.

The game starts with the native deko3d renderer. Useful extras inside `--args`:
`--switch-clocks=boost` (faster clocks), `--switch-render-scale=0.75` (3D at
75% resolution), or `--rendering-driver opengl3 --rendering-method
gl_compatibility` instead of the deko3d flags for the OpenGL renderer. For a C#
game add `--switch-dotnet` and put mono-nx's .NET files in
`sdmc:/switch/godot4/dotnet/` (see [BUILD_SWITCH.md](BUILD_SWITCH.md)). Expect
the first run to stutter while shaders compile; logs are in
`sdmc:/godot/logs/`.

To keep the engine on the console instead, copy the `.nro` to `sdmc:/switch/`
and launch it from hbmenu; without arguments it only runs a game fused into the
`.nro` (`romfs:/game.pck`), so for loose `.pck` files use nxlink as above, or the engine-picker (due for release
soon), which lists your games and launches them with the right settings.

## How do I export my game?
Export it from a normal Godot 4 editor for Android, Linux or Windows (or as a plain
`.pck`) and copy the `.pck` / `.apk` to `sdmc:/godot/`. Sending the `.nro` with
nxlink (`-a <switch ip>`, with `--args` for the flags above) shows the console
output on your PC.

## How to build?
Read [BUILD_SWITCH.md](BUILD_SWITCH.md). In short, with devkitPro's devkitA64,
libnx, deko3d and the switch portlibs installed:

```
bash drivers/deko3d/uam_generate.sh        # once: uam's generated sources
scons platform=switch target=template_release deko3d=yes \
      module_mono_enabled=yes mono_nx_root=../mono-nx
```

For C#, `mono_nx_root` points at a clone of
[exelix11/mono-nx](https://github.com/exelix11/mono-nx) with its prebuilt SDK
(`mono-nx-sdk-linux-x64.zip` from its releases) extracted in the clone's root. Use
the devkitPro toolchain the SDK was built with (`devkitpro/devkita64:20260219` for
`rel-3`). Leave out `module_mono_enabled` for a build without C#.

## How can I get help?
For this version: make an issue on this repo.

Or join the [Discord](https://discordapp.com/invite/yUC3rUk) for better supported
Godot builds!

# Credits
* **The Godot Engine contributors**, for Godot itself.
* **Stary2001**, whose [Switch port](https://github.com/Stary2001/godot) this is
  based on — the heavy lifting!
* **devkitPro / switchbrew**, for devkitA64, libnx, the portlibs and the
  `devkitpro/devkita64` toolchain image.
* **fincs** (devkitPro), for **deko3d** and the **uam** shader compiler that the
  native renderer is built on, and for the nouveau port behind the OpenGL renderer.
  This port would never have been possible without their work.
* **exelix11**, for [mono-nx](https://github.com/exelix11/mono-nx), the Mono/.NET
  runtime and SDK for the Switch that C# support is built on.
* **The Mesa project**, whose GLSL compiler uam is built from, and **switch-mesa /
  nouveau** for OpenGL on the console.
* **The Khronos Group**, for glslang and SPIRV-Cross, used to turn Godot's
  shaders into deko3d ones.
* **cpasjuste**, for help with development.
* **fhidalgosola / utnad**, for their port and help with development.
