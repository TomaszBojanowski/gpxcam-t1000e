// CRC-32 of the card's records (the pairing file and its copy, the time zone, the settings): IEEE 802.3, as zlib's
// crc32() - reflected, polynomial 0xEDB88320, starting and ending with all bits flipped. No hardware dependencies
// (tested on the PC).
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace crc {

constexpr uint32_t POLYNOMIAL = 0xEDB88320; // IEEE 802.3, reflected

inline uint32_t crc32(const uint8_t *data, size_t length)
{
    uint32_t crc = 0xFFFFFFFF;
    for (size_t i = 0; i < length; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++)
            crc = (crc & 1) ? (crc >> 1) ^ POLYNOMIAL : crc >> 1;
    }
    return ~crc;
}

} // namespace crc
