// Bytes as the card writes them: little-endian 32-bit values (its records, the LUMIX location packet) and hex
// digits.
#pragma once

#include <stdint.h>

namespace bytes {

inline void putU32(uint8_t *out, uint32_t value)
{
    for (int i = 0; i < 4; i++)
        out[i] = (uint8_t)(value >> (8 * i));
}

inline uint32_t getU32(const uint8_t *in)
{
    return (uint32_t)in[0] | (uint32_t)in[1] << 8 | (uint32_t)in[2] << 16 | (uint32_t)in[3] << 24;
}

constexpr char HEX_LOWER[] = "0123456789abcdef";

} // namespace bytes
