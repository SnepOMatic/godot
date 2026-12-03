/**************************************************************************/
/*  switch_clocks.h                                                       */
/*  Clock management: applied at boot and re-applied on dock/undock.      */
/**************************************************************************/

#pragma once

#include <stdint.h>

bool switch_clocks_init();
void switch_clocks_set_boost(bool p_boost);
bool switch_clocks_boost_enabled();
void switch_clocks_apply(bool p_docked);
uint32_t switch_clocks_get_gpu_mhz();
void switch_clocks_poll(bool p_docked); // Main thread, per frame: boost watchdog + auto-sleep block while compiling.
void switch_clocks_shutdown();
