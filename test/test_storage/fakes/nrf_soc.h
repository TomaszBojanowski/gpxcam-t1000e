// Fake of the SoftDevice's random numbers (nrf_soc.h, S140 7.3.0) for the storage tests (fake_soc.h).
#pragma once

#include <stdint.h>

#define NRF_SUCCESS 0

uint32_t sd_rand_application_bytes_available_get(uint8_t *p_bytes_available);
uint32_t sd_rand_application_vector_get(uint8_t *p_buff, uint8_t length);
