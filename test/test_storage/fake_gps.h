// The GPS time the fake gps::utcNow() gives (fake_gps.cpp).
#pragma once

#include <stdint.h>

namespace fake_gps {
extern bool hasTime;
extern int64_t utc;
} // namespace fake_gps
