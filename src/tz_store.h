// Keeps the time zone (tz_record.h) in the internal file system as /gpxcam/timezone.bin.
// Without the file the zone is tz_record::DEFAULT_NAME, and nothing is written until the
// zone is set, unless the zone went with the file system (begin()). Loop task only.
#pragma once

#include "posix_tz.h"
#include "tz_record.h"

namespace tz_store {

// Loads the zone; a missing file means the default zone. A damaged file, or a rule that cannot
// be used, loses the zone (logged): the card then leaves the camera's clock alone until a zone is
// chosen. A missing file while the pairing came back from its copy (pairing_store.h) means the zone
// went with the file system: it is lost, and kept so in its file (tz_record.h, byte 6). Call once in
// setup() with storage::ready(); without the file system the zone is lost and nothing is written.
void begin(bool fileSystemMounted, bool pairingRestored);

// What 'status' shows as the zone while it is lost (status_text.h: tz=).
constexpr const char *LOST_ZONE_TEXT = "damaged";

// The zone was lost (a damaged file or file system): no time is written to the camera until one is chosen.
bool lost();

// The rule of the zone in effect, valid after begin().
const posix_tz::Rule &rule();

// The zone in effect as text: its name, or its POSIX rule when that was given directly, or
// LOST_ZONE_TEXT. No spaces. Valid after begin().
const char *zoneText();

// The 'clock' setting: whether the card is to set the camera's clock and time zone when it
// connects; on unless set off (also while the zone is lost). Valid after begin().
bool clockOn();

// Whether the card sets the camera's clock when it connects: the clock on and a zone known.
bool setsClock();

enum class SetResult {
    Saved,     // written and in effect
    Unchanged, // the same setting is already saved
    Unknown,   // neither a name from the tz table nor a usable POSIX TZ rule
    NotSaved,  // writing failed, or the file system is damaged; what is in effect stays as it was
    ZoneLost,  // the clock setting is saved with a zone: none while it is lost ('tz' first)
};

// Sets the zone from a name from the tz table (any case) or a POSIX TZ rule, and saves it;
// the clock setting stays (on after a lost zone).
SetResult set(const char *text);

// Sets whether the card sets the camera's clock, and saves it with the zone (never Unknown).
SetResult setClock(bool on);

// Logs the zone and its rule and, with GPS time, the offset now and what the camera gets, or
// that the clock is off; for 'p' and 'tz'.
void logState();

// Logs the clock setting, or why the camera's clock is left alone; for 'clock'.
void logClock();

#ifdef GPXCAM_TEST_COMMANDS
// Test builds only ('diag tz damage yes'): writes the zone's file with a wrong checksum and loads it again, as at a
// start.
void damageForTest();
#endif

} // namespace tz_store
