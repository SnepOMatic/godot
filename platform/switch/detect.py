import os
import sys

from SCons.Variables import BoolVariable

from methods import print_error
from platform_methods import validate_arch


def get_name():
    return "Switch"


def can_build():
    if "DEVKITPRO" not in os.environ:
        return False
    if not os.path.isdir(os.environ["DEVKITPRO"] + "/devkitA64"):
        return False
    return True


def get_opts():
    return [
        # Experimental, off by default. Builds the scaffold deko3d
        # RenderingDeviceDriver (drivers/deko3d/) and links libdeko3d. Does not
        # render yet; the default renderer remains the GL Compatibility backend.
        BoolVariable("deko3d", "Build the (experimental, WIP) deko3d rendering driver", False),
    ]


def get_flags():
    return {
        "arch": "arm64",
        "target": "template_debug",
        # Homebrew has no Vulkan driver; look into deko
        "vulkan": False,
        "opengl3": True,
        "openxr": False,
        # Embree is not a good fit for aarch64-none-elf.
        "module_raycast_enabled": False,
        "module_upnp_enabled": False,
        # Editor/import-only and unsupported modules a runtime template never
        # needs. Disabling them also avoids the RD-module registration mismatches
        # (betsy/lightmapper_rd/glslang/etc.) seen when RD_ENABLED is on.
        "module_camera_enabled": False,
        "module_lightmapper_rd_enabled": False,
        "module_betsy_enabled": False,
        "module_cvtt_enabled": False,
        "module_xatlas_unwrap_enabled": False,
        # glslang: built only with deko3d=yes (see modules/glslang/config.py), for
        # on-device compilation of shader variants missing from the baked pack.
        # XR classes stay compiled in: game scripts often reference XRServer /
        # XROrigin3D / WebXRInterface etc. even when running flat, and fail to parse
        # without them. (No OpenXR runtime: openxr=False above.) Multiview shaders
        # (gl_ViewIndex doesn't compile under uam) are kept out on deko3d by
        # RendererCompositorRD::is_xr_enabled() returning false instead.
        "disable_xr": False,
        # No W^X JIT pages on Horizon.
        "builtin_pcre2_with_jit": False,
        "supported": [],
    }


def configure(env):
    validate_arch(env["arch"], get_name(), ["arm64"])

    dkp = os.environ["DEVKITPRO"]
    tool_prefix = dkp + "/devkitA64/bin/aarch64-none-elf-"

    env["CC"] = tool_prefix + "gcc"
    env["CXX"] = tool_prefix + "g++"
    env["LINK"] = tool_prefix + "g++"
    env["AR"] = tool_prefix + "ar"
    env["RANLIB"] = tool_prefix + "ranlib"
    env["STRIP"] = tool_prefix + "strip"

    env["ENV"]["DEVKITPRO"] = dkp
    env["ENV"]["PATH"] = dkp + "/portlibs/switch/bin:" + dkp + "/devkitA64/bin:" + os.environ["PATH"]

    arch_flags = ["-march=armv8-a+crc+crypto", "-mtune=cortex-a57", "-mtp=soft", "-fPIE"]
    env.Prepend(CCFLAGS=arch_flags + ["-ffunction-sections", "-fdata-sections"])

    env.Prepend(CPPPATH=["#platform/switch"])
    env.Append(CPPDEFINES=["__SWITCH__", "HORIZON_ENABLED", "UNIX_ENABLED"])
    env.Append(CPPDEFINES=["PTHREAD_NO_RENAME"])  # no pthread_setname_np in devkitA64

    if env["opengl3"]:
        env.Append(CPPDEFINES=["GLES3_ENABLED"])
    # Jolt has no Horizon detection; but its BSD profile matches what libnx
    # provides (pthread semaphores, no prctl/glibc-isms). Predefining a
    # JPH_PLATFORM_* macro is Jolt's intended override mechanism.
    env.Append(CPPDEFINES=["JPH_PLATFORM_BSD"])
    env.Prepend(CPPPATH=[dkp + "/portlibs/switch/include"])
    env.Append(CPPFLAGS=["-isystem", dkp + "/libnx/include"])

    env.Append(LIBPATH=[dkp + "/portlibs/switch/lib", dkp + "/libnx/lib"])
    env.Prepend(LINKFLAGS=arch_flags + ["-specs=" + dkp + "/libnx/switch.specs"])
    # Give every thread at least a 2 MB stack (see switch_mbedtls_entropy.c).
    env.Append(LINKFLAGS=["-Wl,--wrap=pthread_create"])
    env.Append(LIBS=["EGL", "GLESv2", "glapi", "drm_nouveau", "nx"])

    # Experimental deko3d RenderingDeviceDriver scaffold (drivers/deko3d/).
    # Off by default; enable with `deko3d=yes`. The default renderer stays GL.
    if env["deko3d"]:
        # RD_ENABLED pulls in the RenderingDevice layer and RendererCompositorRD,
        # which the deko3d driver plugs into (same as VULKAN_ENABLED/METAL_ENABLED
        # do on other platforms).
        env.Append(CPPDEFINES=["DEKO3D_ENABLED", "RD_ENABLED"])
        # Debug templates link the validation-heavy libdeko3dd; release links libdeko3d.
        # Prepend (not append): deko3d depends on libnx symbols (e.g. the error
        # applet), so with a single-pass linker it must appear BEFORE -lnx.
        env.Prepend(LIBS=["deko3dd" if env["target"] == "template_debug" else "deko3d"])

    # LTO
    if env["lto"] == "auto":
        env["lto"] = "none"
    if env["lto"] != "none":
        if env["lto"] == "thin":
            print_error("ThinLTO is only compatible with LLVM, use `lto=full` instead.")
            sys.exit(255)
        env.Append(CCFLAGS=["-flto"])
        # =auto: run the LTRANS (code generation) stage on all cores. The WPA stage
        # before it is inherently single-threaded.
        env.Append(LINKFLAGS=["-flto=auto"])
        # LTO inlines across translation units at link time, which makes GCC's
        # -Wstringop-overflow / -Warray-bounds flag mbedTLS's constant-time helpers
        # (mbedtls_ct_memcpy_if writing through a pointer it can't bound) as overflows.
        # Known GCC false positives; the code is correct. Silence them at link time.
        env.Append(LINKFLAGS=["-Wno-stringop-overflow", "-Wno-array-bounds"])
        # Same story for these, all GCC LTO false positives seen on upstream code:
        # -Wodr: text_server_adv's ICU data stub declares the ICU data symbol with its
        #   own struct type (intentional; same layout).
        # -Wfree-nonheap-object: CowData's static empty-buffer path in Object binds.
        # -Walloc-size-larger-than: an unreachable size_t(-1) path in ICU filteredbrk.
        env.Append(LINKFLAGS=["-Wno-odr", "-Wno-lto-type-mismatch", "-Wno-free-nonheap-object", "-Wno-alloc-size-larger-than"])
        env["AR"] = tool_prefix + "gcc-ar"
        env["RANLIB"] = tool_prefix + "gcc-ranlib"
