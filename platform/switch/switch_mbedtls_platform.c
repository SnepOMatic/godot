/**************************************************************************/
/*  switch_mbedtls_platform.c                                             */
/*  mbedTLS platform hooks for Horizon (see switch_mbedtls_config.h).    */
/*  Entropy (mbedtls_hardware_poll) is provided by core/crypto via       */
/*  OS_Switch::get_entropy().                                            */
/**************************************************************************/

#include <stddef.h>
#include <stdint.h>
#include <time.h>

// MBEDTLS_PLATFORM_MS_TIME_ALT: monotonic milliseconds for TLS/DTLS timers.
typedef int64_t mbedtls_ms_time_t;

mbedtls_ms_time_t mbedtls_ms_time(void) {
	struct timespec tv;
	if (clock_gettime(CLOCK_MONOTONIC, &tv) != 0) {
		return (mbedtls_ms_time_t)time(NULL) * 1000;
	}
	return (mbedtls_ms_time_t)tv.tv_sec * 1000 + tv.tv_nsec / 1000000;
}

// MBEDTLS_TIMING_ALT: minimal monotonic timers for DTLS.
#include "timing_alt.h"

static uint64_t now_ms(void) {
	struct timespec tv;
	if (clock_gettime(CLOCK_MONOTONIC, &tv) != 0) {
		return (uint64_t)time(NULL) * 1000u;
	}
	return (uint64_t)tv.tv_sec * 1000u + (uint64_t)tv.tv_nsec / 1000000u;
}

unsigned long mbedtls_timing_get_timer(struct mbedtls_timing_hr_time *val, int reset) {
	uint64_t now = now_ms();
	if (reset) {
		val->start_ms = now;
		return 0;
	}
	return (unsigned long)(now - val->start_ms);
}

void mbedtls_timing_set_delay(void *data, uint32_t int_ms, uint32_t fin_ms) {
	mbedtls_timing_delay_context *ctx = (mbedtls_timing_delay_context *)data;
	ctx->int_ms = int_ms;
	ctx->fin_ms = fin_ms;
	if (fin_ms != 0) {
		(void)mbedtls_timing_get_timer(&ctx->timer, 1);
	}
}

int mbedtls_timing_get_delay(void *data) {
	mbedtls_timing_delay_context *ctx = (mbedtls_timing_delay_context *)data;
	unsigned long elapsed_ms;
	if (ctx->fin_ms == 0) {
		return -1;
	}
	elapsed_ms = mbedtls_timing_get_timer(&ctx->timer, 0);
	if (elapsed_ms >= ctx->fin_ms) {
		return 2;
	}
	if (elapsed_ms >= ctx->int_ms) {
		return 1;
	}
	return 0;
}
