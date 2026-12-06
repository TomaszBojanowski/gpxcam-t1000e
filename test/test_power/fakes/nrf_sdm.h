// Fake of the SoftDevice's enable state (nrf_sdm.h, S140 7.3.0) for the power tests.
#pragma once

#include <stdint.h>

uint32_t sd_softdevice_is_enabled(uint8_t *p_softdevice_enabled);
