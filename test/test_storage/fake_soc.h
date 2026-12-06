// The SoftDevice's random numbers in the storage tests: made-up bytes 0x11, 0x12, ..., the 16 of a card id from
// availableAtMs on (the test clock, fake_flash.h), or none at all.
#pragma once

#include <stdint.h>

namespace fake_soc {
extern bool randomAvailable;
extern uint32_t availableAtMs;
void reset();
} // namespace fake_soc
