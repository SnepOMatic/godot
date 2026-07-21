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

## Manual steps

```
docker run --rm -it -v D:\Source\godot-switch:/godot-switch devkitpro/devkita64 bash
```

Inside the container (each fresh container needs these - the image is not
persisted when using `--rm`):

```
apt-get update && apt-get install -y scons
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

| Flag | Effect |
|------|--------|
| `--verbose` | Verbose engine logging (forced on in debug templates) |
| `--switch-perf` | Frame-cost breakdown every 5s (GPU MHz, process/physics ms, draw calls, node/object counts, VRAM) |
| `--switch-os-name=<Name>` | Identity reported via `OS.get_name()` (`Android`, `Windows`, `macOS`, `Linux`, `iOS`). Default `Switch`. `OS.has_feature("switch")` is always true. |
| `--switch-clocks=boost` | Opt into boost-profile clocks (CPU 1785 / GPU 768 docked, 460 handheld), re-applied on dock/undock. Off by default - engine uses system clocks like a normal title. |
| `--main-pack <path>` | Load a specific `.pck` (also `.zip`; `.apk` on the 3.6 branch) |

## Packaging a game

Build a `.pck` from a project directory without the editor:

```
python3 scripts/make_pck.py <project_dir> <out.pck>       # v2 (Godot 4.x)
python3 scripts/make_pck.py --v1 <project_dir> <out.pck>  # v1 (Godot 3.x)
```

Fused builds (engine + game.pck in romfs) auto-load `romfs:/game.pck` on boot.

## Notes

- The `switch-build.sh` image bakes in `switch-mesa`; a bare
  `devkitpro/devkita64` container fails to link the GL driver without it.
