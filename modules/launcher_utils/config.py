def can_build(env, platform):
    return True


def configure(env):
    pass


def is_enabled():
    # Disabled by default. Enable for the loader NRO:
    #   scons platform=switch target=template_release module_launcher_utils_enabled=yes
    return False
