// Fake of the core's flash layer (libraries/InternalFileSytem/src/flash/flash_nrf5x.h) for the storage tests: the
// flash of the card's data area in memory at its real addresses (fake_flash.h).
#pragma once

#include <stdint.h>

#define FLASH_NRF52_PAGE_SIZE 4096

void flash_nrf5x_flush(void);
bool flash_nrf5x_erase(uint32_t addr);
int flash_nrf5x_write(uint32_t dst, void const *src, uint32_t len);
