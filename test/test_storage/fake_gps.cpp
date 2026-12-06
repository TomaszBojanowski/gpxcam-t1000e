// The GPS for the stores (tz_store's log of the offset now): no time unless a test gives one.
#include "gps.h"

#include "fake_gps.h"

namespace fake_gps {
bool hasTime = false;
int64_t utc = 0;
} // namespace fake_gps

namespace gps {

bool utcNow(int64_t *unixSeconds)
{
    if (fake_gps::hasTime)
        *unixSeconds = fake_gps::utc;
    return fake_gps::hasTime;
}

} // namespace gps
