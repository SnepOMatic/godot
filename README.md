# Godot 4 for Switch

It's a port of the Godot open source game engine to the Switch, via homebrew libraries provided by devkitPro/switchbrew.
See the original README-original.md for info about Godot.

This version primarily was to see if Android builds could run with little/no modification.

This borrows off [Stary2001](https://github.com/Stary2001/godot)'s port.

## Issues

I have dev'd/tested this against 1 (one) commercially released game.
Everything "works" as far as you'd expect.
However, 3D heavy games will chug. (The game was ~30-40 FPS in a simple scene, ~7 FPS in a busy scene)
Overclocking helps, but not ideal.
The next goal is to learn/implement Deko3D to have closer access to the GPU. (It's Vulkan-like afaik).

## Releases
I have no releases yet.

See [Stary's GitHub releases page](https://github.com/Stary2001/godot/releases) for pre-built editors for Windows, macOS and Linux.

## How do I export my game?
The editor builds above add a `Switch` exporter to the list - it will generate a .nro and a .pck file that can be transferred to your Switch.
If additional debugging is required, sending the nro via nxlink (make sure to send it to the right place with the -p argument) will allow the output of the console to be viewed on PC.

## How to build?
You shouldn't need to build the engine if you use a release as the templates should be included - these instructions are for development!

[See the official docs](https://docs.godotengine.org/en/latest/development/compiling/)
for compilation instructions for every officially supported platform.

### For Switch:

Read [BUILD_SWITCH.md](https://github.com/SnepOMatic/godot/BUILD_SWITCH.md)

## How can I get help?
For this version: Make an issue on this repo.

Or join the [Discord](https://discordapp.com/invite/yUC3rUk) for better supported Godot builds!

# Credits
* Stary2001 for the heavy lifting!
* Thanks to devkitPro / switchbrew for producing devkitA64/libnx.
* Extra special thanks to fincs from devkitPro - This port would have never been possible without their port of the open source nouveau graphics driver.
* cpasjuste for help with development.
* fhidalgosola/utnad for their port / help with development.