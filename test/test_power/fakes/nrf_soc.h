// Fake of the SoftDevice's POWER calls (nrf_soc.h, S140 7.3.0) for the power tests: recorded in fake_power.h.
#pragma once

#include <stdint.h>

uint32_t sd_power_gpregret_clr(uint32_t gpregret_id, uint32_t gpregret_msk);
uint32_t sd_power_gpregret_set(uint32_t gpregret_id, uint32_t gpregret_msk);
uint32_t sd_power_system_off(void);
