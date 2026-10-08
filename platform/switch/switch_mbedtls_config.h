/**************************************************************************/
/*  switch_mbedtls_config.h                                               */
/*  mbedTLS configuration for Horizon: default config + the same tweaks  */
/*  godot_module_mbedtls_config.h applies, plus Switch specifics.        */
/**************************************************************************/

#pragma once

#include <mbedtls/mbedtls_config.h>

// Disable weak cryptography (mirrors godot_module_mbedtls_config.h).
#undef MBEDTLS_KEY_EXCHANGE_DHE_PSK_ENABLED
#undef MBEDTLS_KEY_EXCHANGE_DHE_RSA_ENABLED
#undef MBEDTLS_DES_C
#undef MBEDTLS_DHM_C

#ifdef THREADS_ENABLED
#define MBEDTLS_THREADING_C
#define MBEDTLS_THREADING_ALT
#define GODOT_MBEDTLS_THREADING_ALT
#endif

// ARMv8 AES instructions: detection is only implemented on Linux.
#undef MBEDTLS_AESCE_C

// Disable deprecated
#define MBEDTLS_DEPRECATED_REMOVED

// --- Horizon specifics ---

// No /dev/urandom or getrandom(); entropy comes from the OS csrng via
// mbedtls_hardware_poll() (core/crypto/crypto_core.cpp -> OS_Switch::get_entropy).
#define MBEDTLS_NO_PLATFORM_ENTROPY
#define MBEDTLS_ENTROPY_HARDWARE_ALT

// Godot drives TLS through its own StreamPeer BIO callbacks; mbedTLS's own
// socket layer neither works nor is needed on Horizon.
#undef MBEDTLS_NET_C

// newlib defines neither `unix` nor _POSIX_VERSION >= 199309L, so mbedTLS
// cannot pick a monotonic clock by itself; we provide mbedtls_ms_time()
// (see switch_mbedtls_entropy.c).
#define MBEDTLS_PLATFORM_MS_TIME_ALT

// Same story for the timing module (DTLS retransmission timers): the stock
// implementation is Unix/Windows only. Provided in switch_mbedtls_entropy.c.
#define MBEDTLS_TIMING_ALT
