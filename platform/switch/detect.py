import os
import platform
import sys
import os.path


def is_active():
    return True


def get_name():
    return "Switch"


def can_build():
    # Check the minimal dependencies
    if "DEVKITPRO" not in os.environ:
        print("DEVKITPRO not defined in environment.. switch diabled.")
        return False

    if os.system("pkg-config --version > /dev/null"):
        print("pkg-config not found.. switch disabled.")
        return False

    if not os.path.exists("{}/devkitA64".format(os.environ.get("DEVKITPRO"))):
        print("devkitA64 not found.. switch disabled.")
        return False

    if not os.path.exists("{}/portlibs/switch/bin/aarch64-none-elf-pkg-config".format(os.environ.get("DEVKITPRO"))):
        print("aarch64-none-elf-pkg-config not found.. switch disabled.")
        return False
    return True


def get_opts():

    from SCons.Variables import BoolVariable, EnumVariable

    return [
        BoolVariable("use_sanitizer", "Use LLVM compiler address sanitizer", False),
        BoolVariable("use_leak_sanitizer", "Use LLVM compiler memory leaks sanitizer (implies use_sanitizer)", False),
        EnumVariable("debug_symbols", "Add debugging symbols to release builds", "yes", ("yes", "no", "full")),
        BoolVariable("separate_debug_symbols", "Create a separate file containing debugging symbols", False),
        BoolVariable("touch", "Enable touch events", True),
        # Experimental deko3d rasterizer (drivers/deko3d, see PLAN.md). GL stays the default.
        BoolVariable("deko3d", "Build the (WIP) deko3d rasterizer + on-device uam shader compiler", False),
    ]


def get_flags():
    # Thirdparty libraries are built from Godot's bundled copies, like the Godot 4
    # Switch port: the devkitPro portlibs for most of them aren't installed in the
    # build container (scripts/Dockerfile.switch), and the bundled versions are the
    # ones 3.6.3 is tested with. Override any of these on the command line.
    return [
        ("tools", False),
        ("builtin_bullet", True),
        ("builtin_enet", True),
        ("builtin_freetype", True),
        ("builtin_libogg", True),
        ("builtin_libpng", True),
        ("builtin_libtheora", True),
        ("builtin_libvorbis", True),
        ("builtin_libvpx", True),
        ("builtin_libwebp", True),
        ("builtin_wslay", True),
        ("builtin_mbedtls", True),
        ("builtin_miniupnpc", True),
        ("builtin_opus", True),
        ("builtin_pcre2", True),
        ("builtin_pcre2_with_jit", False),  # No W^X JIT pages (sys/mman.h) on Horizon.
        # UPnP needs if_nametoindex()/if_indextoname(), which libnx doesn't provide.
        ("module_upnp_enabled", False),
        ("builtin_squish", True),
        ("builtin_zlib", True),
        ("builtin_zstd", True),
    ]


def configure(env):
    env["CC"] = "aarch64-none-elf-gcc"
    env["CXX"] = "aarch64-none-elf-g++"
    env["LD"] = "aarch64-none-elf-ld"

    ## Build type

    dkp = os.environ.get("DEVKITPRO")
    env["ENV"]["DEVKITPRO"] = dkp
    updated_path = "{}/portlibs/switch/bin:{}/devkitA64/bin:".format(dkp, dkp) + os.environ["PATH"]
    env["ENV"]["PATH"] = updated_path
    os.environ["PATH"] = updated_path  # os environment has to be updated for subprocess calls

    arch = ["-march=armv8-a", "-mtune=cortex-a57", "-mtp=soft", "-fPIE"]
    env.Prepend(CCFLAGS=arch + ["-ffunction-sections"])

    env.Prepend(CPPPATH=["{}/portlibs/switch/include".format(dkp)])
    env.Prepend(CPPFLAGS=["-isystem", "{}/libnx/include".format(dkp)])
    env.Prepend(CPPFLAGS=["-D__SWITCH__", "-DPOSH_COMPILER_GCC", "-DPOSH_OS_HORIZON", '-DPOSH_OS_STRING=\\"horizon\\"'])

    env.Append(LIBPATH=["{}/portlibs/switch/lib".format(dkp), "{}/libnx/lib".format(dkp)])
    env.Prepend(LINKFLAGS=arch + ["-specs={}/libnx/switch.specs".format(dkp)])
    # Spread threads over the three application cores + 2 MB stacks
    # (platform/switch/switch_thread_wrap.c).
    env.Append(LINKFLAGS=["-Wl,--wrap=pthread_create"])

    if env["target"] == "release":
        # -O3 -ffast-math is identical to -Ofast. We need to split it out so we can selectively disable
        # -ffast-math in code for which it generates wrong results.
        if env["optimize"] == "speed":  # optimize for speed (default)
            env.Prepend(CCFLAGS=["-O3", "-ffast-math"])
        else:  # optimize for size
            env.Prepend(CCFLAGS=["-Os"])

        if env["debug_symbols"] == "yes":
            env.Prepend(CCFLAGS=["-g1"])
        if env["debug_symbols"] == "full":
            env.Prepend(CCFLAGS=["-g2"])

    if env["target"] in ("release_debug", "debug"):
        # Keep frame pointers so switch_crash_handler.c can produce a backtrace.
        env.Append(CCFLAGS=["-fno-omit-frame-pointer"])

    if env["target"] == "release":
        pass
    elif env["target"] == "release_debug":
        if env["optimize"] == "speed":  # optimize for speed (default)
            env.Prepend(CCFLAGS=["-O2", "-ffast-math", "-DDEBUG_ENABLED"])
        else:  # optimize for size
            env.Prepend(CCFLAGS=["-Os", "-DDEBUG_ENABLED"])

        if env["debug_symbols"] == "yes":
            env.Prepend(CCFLAGS=["-g1"])
        if env["debug_symbols"] == "full":
            env.Prepend(CCFLAGS=["-g2"])

    elif env["target"] == "debug":
        env.Prepend(CCFLAGS=["-g3", "-DDEBUG_ENABLED", "-DDEBUG_MEMORY_ENABLED"])
        # env.Append(LINKFLAGS=['-rdynamic'])

    ## Architecture

    env["bits"] = "64"

    # leak sanitizer requires (address) sanitizer
    if env["use_sanitizer"] or env["use_leak_sanitizer"]:
        env.Append(CCFLAGS=["-fsanitize=address", "-fno-omit-frame-pointer"])
        env.Append(LINKFLAGS=["-fsanitize=address"])
        env.extra_suffix += "s"
        if env["use_leak_sanitizer"]:
            env.Append(CCFLAGS=["-fsanitize=leak"])
            env.Append(LINKFLAGS=["-fsanitize=leak"])

    # LTO (3.6 unified `use_lto` into the global `lto` enum option)
    if env["lto"] == "auto":  # Full LTO for production builds.
        env["lto"] = "full"

    if env["lto"] != "none":
        if env["lto"] == "thin":
            print("ThinLTO is only compatible with LLVM, use `lto=full` instead.")
            sys.exit(255)
        env.Append(CCFLAGS=["-flto"])
        if env.GetOption("num_jobs") > 1:
            env.Append(LINKFLAGS=["-flto=" + str(env.GetOption("num_jobs"))])
        else:
            env.Append(LINKFLAGS=["-flto"])

        env["RANLIB"] = "aarch64-none-elf-gcc-ranlib"
        env["AR"] = "aarch64-none-elf-gcc-ar"
    else:
        env["RANLIB"] = "aarch64-none-elf-ranlib"
        env["AR"] = "aarch64-none-elf-ar"

    env.Append(CCFLAGS=["-pipe"])
    env.Append(LINKFLAGS=["-pipe"])

    ## Dependencies

    if env["touch"]:
        env.Append(CPPFLAGS=["-DTOUCH_ENABLED"])

    # freetype depends on libpng and zlib, so bundling one of them while keeping others
    # as shared libraries leads to weird issues
    if env["builtin_freetype"] or env["builtin_libpng"] or env["builtin_zlib"]:
        env["builtin_freetype"] = True
        env["builtin_libpng"] = True
        env["builtin_zlib"] = True

    if not env["builtin_freetype"]:
        env.ParseConfig("aarch64-none-elf-pkg-config freetype2 --cflags --libs")

    if not env["builtin_libpng"]:
        env.ParseConfig("aarch64-none-elf-pkg-config libpng --cflags --libs")

    if not env["builtin_bullet"]:
        # We need at least version 2.88
        import subprocess

        bullet_version = subprocess.check_output(["aarch64-none-elf-pkg-config", "bullet", "--modversion"]).strip()
        if str(bullet_version) < "2.88":
            # Abort as system bullet was requested but too old
            print(
                "Bullet: System version {0} does not match minimal requirements ({1}). Aborting.".format(
                    bullet_version, "2.88"
                )
            )
            sys.exit(255)
        env.ParseConfig("aarch64-none-elf-pkg-config bullet --cflags --libs")

    if not env["builtin_enet"]:
        env.ParseConfig("aarch64-none-elf-pkg-config libenet --cflags --libs")

    if not env["builtin_squish"] and env["tools"]:
        env.ParseConfig("aarch64-none-elf-pkg-config libsquish --cflags --libs")

    if not env["builtin_zstd"]:
        env.ParseConfig("aarch64-none-elf-pkg-config libzstd --cflags --libs")

    # Sound and video libraries
    # Keep the order as it triggers chained dependencies (ogg needed by others, etc.)

    if not env["builtin_libtheora"]:
        env["builtin_libogg"] = False  # Needed to link against system libtheora
        env["builtin_libvorbis"] = False  # Needed to link against system libtheora
        env.ParseConfig("aarch64-none-elf-pkg-config theora theoradec --cflags --libs")
    # (No x86 libtheora asm: platform.machine() is the build host, not the aarch64 target.)

    if not env["builtin_libvpx"]:
        env.ParseConfig("aarch64-none-elf-pkg-config vpx --cflags --libs")

    if not env["builtin_libvorbis"]:
        env["builtin_libogg"] = False  # Needed to link against system libvorbis
        env.ParseConfig("aarch64-none-elf-pkg-config vorbis vorbisfile --cflags --libs")

    if not env["builtin_opus"]:
        env["builtin_libogg"] = False  # Needed to link against system opus
        env.ParseConfig("aarch64-none-elf-pkg-config opus opusfile --cflags --libs")

    if not env["builtin_libogg"]:
        env.ParseConfig("aarch64-none-elf-pkg-config ogg --cflags --libs")

    if not env["builtin_libwebp"]:
        env.ParseConfig("aarch64-none-elf-pkg-config libwebp --cflags --libs")

    if not env["builtin_mbedtls"]:
        # mbedTLS does not provide a pkgconfig config yet. See https://github.com/ARMmbed/mbedtls/issues/228
        env.Append(LIBS=["mbedtls", "mbedx509", "mbedcrypto"])

    if not env["builtin_wslay"]:
        env.ParseConfig("aarch64-none-elf-pkg-config libwslay --cflags --libs")

    if not env["builtin_miniupnpc"]:
        env.ParseConfig("aarch64-none-elf-pkg-config miniupnpc --cflags --libs")

    # On Linux wchar_t should be 32-bits
    # 16-bit library shouldn't be required due to compiler optimisations
    if not env["builtin_pcre2"]:
        env.ParseConfig("aarch64-none-elf-pkg-config libpcre2-32 --cflags --libs")

    ## Flags

    # Linkflags below this line should typically stay the last ones
    # if not env['builtin_zlib']:
    #    env.ParseConfig('aarch64-none-elf-pkg-config zlib --cflags --libs')

    env.Append(CPPPATH=["#platform/switch"])
    env.Append(
        CPPFLAGS=[
            "-DHORIZON_ENABLED",
            "-DLIBC_FILEIO_ENABLED",
            "-DOPENGL_ENABLED",
            "-DGLES_ENABLED",
            "-DPTHREAD_ENABLED",
        ]
    )
    env.Append(CPPFLAGS=["-DPTHREAD_NO_RENAME"])

    if env["deko3d"]:
        env.Append(CPPFLAGS=["-DDEKO3D_ENABLED"])
        # Debug builds link the validating libdeko3dd; release links libdeko3d.
        # Prepend: deko3d depends on libnx, so it must precede -lnx on the link line.
        env.Prepend(LIBS=["deko3dd" if env["target"] == "debug" else "deko3d"])
    env.Append(LIBS=["EGL", "GLESv2", "glapi", "drm_nouveau", "nx"])

    # -lglad -lEGL -lglapi -ldrm_nouveau
