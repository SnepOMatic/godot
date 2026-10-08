/**************************************************************************/
/*  switch_libc_compat.c                                                  */
/*  Small libc / thirdparty shims for Horizon (devkitA64 newlib + libnx). */
/**************************************************************************/

#include <errno.h>
#include <unistd.h>

// newlib declares sysconf() but devkitA64 doesn't implement it. Builtin libvpx
// asks for the online CPU count. Applications get 3 of the Switch's 4 cores.
__attribute__((weak)) long sysconf(int p_name) {
	switch (p_name) {
#ifdef _SC_NPROCESSORS_ONLN
		case _SC_NPROCESSORS_ONLN:
#endif
#ifdef _SC_NPROCESSORS_CONF
		case _SC_NPROCESSORS_CONF:
#endif
			return 3;
		default:
			errno = EINVAL;
			return -1;
	}
}

// Builtin libvpx: vpx_config.h sets ARCH_ARM for __aarch64__, so the generic VP8
// code calls arm_cpu_caps(), whose implementation (vpx_ports/arm_cpudetect.c) is
// only built when the WebM ARM SIMD path is enabled -- not on Switch. Report no
// SIMD extensions so the C paths are used.
__attribute__((weak)) int arm_cpu_caps(void) {
	return 0;
}
