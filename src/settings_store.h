// Keeps the card's own settings (settings_record.h) in the internal file system as
// /gpxcam/settings.bin. Without the file the defaults apply (sound loud, updates normal, shutter off), and
// nothing is written until a setting is changed. Loop task only.
#pragma once

#include "link_policy.h"
#include "sound_rules.h"

namespace settings_store {

// Loads the settings; a missing file means the defaults, and so (logged) does a damaged one.
// Call once in setup() with storage::ready(); without the file system the defaults are used and
// nothing is written.
void begin(bool fileSystemMounted);

// The settings in effect; valid after begin().
sound_rules::Setting sound();
link_policy::Updates updates();
bool shutter();

enum class SetResult {
    Saved,     // written and in effect
    Unchanged, // the same setting is already saved
    NotSaved,  // writing failed; what is in effect stays as it was
};

SetResult setSound(sound_rules::Setting setting);
SetResult setUpdates(link_policy::Updates updates);
SetResult setShutter(bool on);

// Log one setting ('sound', 'updates', 'shutter') or all ('p').
void logSound();
void logUpdates();
void logShutter();
void logState();

} // namespace settings_store
