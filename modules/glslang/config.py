def can_build(env, platform):
    # glslang is only needed when Vulkan, Direct3D 12 or Metal-based renderers are available,
    # as OpenGL doesn't use glslang.
    # deko3d (Switch) also compiles shaders on device: GLSL -> SPIR-V here, then
    # SPIRV-Cross + uam (drivers/deko3d), for variants missing from the baked pack.
    return env["vulkan"] or env["d3d12"] or env["metal"] or env.get("deko3d", False)


def configure(env):
    pass
