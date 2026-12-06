// The SoftDevice's random numbers in the storage tests: made-up bytes 0x11, 0x12, ..., or none at all.
#pragma once

namespace fake_soc {
extern bool randomAvailable;
void reset();
} // namespace fake_soc
