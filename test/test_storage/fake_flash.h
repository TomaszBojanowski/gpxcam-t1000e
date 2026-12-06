// The flash of the card's data area for the storage tests: 0xEB000-0xF3FFF (the pairing copy's two pages and the
// file system's seven), mapped into the test at the same addresses, so that the card's code reads it as it reads the
// chip's flash. Writes go through a page cache that flash_nrf5x_flush() erases and programs, as the core's
// flash_cache.c does; a test can make the next flush lose power after the erase.
#pragma once

#include <stdint.h>

namespace fake_flash {

constexpr uint32_t START = 0xEB000;
constexpr uint32_t END = 0xF4000;

uint8_t *at(uint32_t address);
void failNextWrite(int skip = 0); // a flash_nrf5x_write() refuses (returns 0), after `skip` that go through
void losePowerInNextFlush();   // the page is left erased, its new bytes lost
void failEraseAt(uint32_t page); // flash_nrf5x_erase() of this page fails
extern int resets;             // NVIC_SystemReset() calls
extern uint32_t resetAtMs;     // when the last one came
extern uint32_t nowMs;         // millis(); delay() advances it

void reset(); // all erased (0xFF), no failure set
} // namespace fake_flash
