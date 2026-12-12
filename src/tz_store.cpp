#include "tz_store.h"

#include <string.h>

#include "gps.h"
#include "log.h"
#include "record_file.h"
#include "tz_table.h"

namespace {

constexpr const char *PATH = RECORD_DIRECTORY "/timezone.bin";
constexpr const char *TEMP_PATH = RECORD_DIRECTORY "/timezone.tmp";
static_assert(tz_record::SIZE <= record_file::MAX_SIZE, "one block");

constexpr int32_t SECONDS_PER_MINUTE = 60;
constexpr int32_t MINUTES_PER_HOUR = 60;

tz_record::Record current = {};
posix_tz::Rule currentRule = {};
bool fileSystemReady = false;
bool savedInFile = false; // current comes from the file (its rule maybe from a newer tz table)
bool zoneLost = false;    // no usable zone (lost(), begin() says when): the camera's clock is left alone

void useDefault()
{
    current = tz_record::defaultRecord();
    posix_tz::parse(current.rule, &currentRule); // the table's rule for the default zone (tested)
    savedInFile = false;
}

// False if the file is missing; otherwise *status says whether *record was read.
bool readFile(tz_record::Record *record, tz_record::Status *status)
{
    uint8_t data[tz_record::SIZE + 1]; // one byte more, to notice a longer file
    size_t length = 0;
    if (!record_file::read(PATH, data, sizeof(data), &length))
        return false;
    *status = tz_record::decode(data, length, record);
    return true;
}

bool sameRecord(const tz_record::Record &a, const tz_record::Record &b)
{
    return strcmp(a.name, b.name) == 0 && strcmp(a.rule, b.rule) == 0 && a.clockOff == b.clockOff;
}

bool writeFile(const tz_record::Record &record)
{
    uint8_t data[tz_record::SIZE];
    tz_record::encode(record, data);
    return record_file::write(PATH, TEMP_PATH, data, sizeof(data));
}

void loseZone()
{
    zoneLost = true;
    logger::line("tz: the time zone was lost - the camera's clock is left alone until one is chosen ('tz <zone>' or "
                 "the card page)");
}

// The zone went with an erased or replaced file system: kept as lost in its file, so that a restart does not bring
// the default zone back before one is chosen.
void markLost()
{
    tz_record::Record marker = tz_record::defaultRecord();
    marker.zoneLost = true;
    if (!writeFile(marker))
        logger::line("tz: could not write the time zone file");
    loseZone();
}

} // namespace

namespace tz_store {

bool begin(bool fileSystemMounted, bool pairingFileWasMissing)
{
    useDefault();
    zoneLost = false;
    fileSystemReady = fileSystemMounted;
    if (!fileSystemReady) { // its file cannot be read: the zone is lost (storage.h says how to repair it)
        zoneLost = true;
        logger::line("tz: the file system is damaged - the time zone is lost; the camera's clock is left alone");
        return false;
    }
    tz_record::Record loaded;
    tz_record::Status status = tz_record::Status::Ok;
    if (!readFile(&loaded, &status)) {
        if (!pairingFileWasMissing)
            return true; // never set: the default zone
        markLost();
        return false;
    }
    if (status != tz_record::Status::Ok) {
        logger::line("tz: %s is damaged (%s)", PATH, tz_record::statusText(status));
        loseZone();
        return false;
    }
    if (loaded.zoneLost) {
        loseZone();
        return false;
    }
    tz_record::updateFromTable(&loaded);
    posix_tz::Rule parsed;
    if (!posix_tz::parse(loaded.rule, &parsed)) {
        logger::line("tz: the rule in %s cannot be used", PATH);
        loseZone();
        return false;
    }
    current = loaded;
    currentRule = parsed;
    savedInFile = true;
    return true;
}

const posix_tz::Rule &rule()
{
    return currentRule;
}

bool lost()
{
    return zoneLost;
}

const char *zoneText()
{
    if (zoneLost)
        return LOST_ZONE_TEXT;
    return current.name[0] != '\0' ? current.name : current.rule;
}

SetResult set(const char *text)
{
    tz_record::Record wanted;
    posix_tz::Rule parsed;
    if (!tz_record::fromInput(text, &wanted) || !posix_tz::parse(wanted.rule, &parsed))
        return SetResult::Unknown;
    wanted.clockOff = current.clockOff;
    if (savedInFile && sameRecord(wanted, current))
        return SetResult::Unchanged;
    if (!fileSystemReady || !writeFile(wanted))
        return SetResult::NotSaved;
    current = wanted;
    currentRule = parsed;
    savedInFile = true;
    zoneLost = false;
    return SetResult::Saved;
}

bool clockOn()
{
    return !current.clockOff;
}

bool setsClock()
{
    return !current.clockOff && !zoneLost;
}

SetResult setClock(bool on)
{
    if (!fileSystemReady)
        return SetResult::NotSaved;
    if (zoneLost)
        return SetResult::ZoneLost;
    tz_record::Record wanted = current;
    wanted.clockOff = !on;
    if (savedInFile && sameRecord(wanted, current))
        return SetResult::Unchanged;
    if (!writeFile(wanted))
        return SetResult::NotSaved;
    current = wanted;
    savedInFile = true;
    return SetResult::Saved;
}

void logState()
{
    if (zoneLost && !fileSystemReady) {
        logger::transient("tz: lost - the file system is damaged; the camera's clock is left alone");
        return;
    }
    if (zoneLost) {
        logger::transient("tz: lost - the camera's clock is left alone until a zone is chosen ('tz <zone>')");
        return;
    }
    if (current.name[0] != '\0')
        logger::transient("tz: %s%s, rule %s (tz database %s)", current.name, savedInFile ? "" : " (default)",
                          current.rule, tz_table::tzdataVersion());
    else
        logger::transient("tz: rule %s, given directly", current.rule);
    if (current.clockOff) {
        logger::transient("tz: clock off - the card does not set the camera's clock or time zone");
        return;
    }
    int64_t now = 0;
    if (!gps::utcNow(&now))
        return;
    const int32_t offset = posix_tz::utcOffsetSeconds(currentRule, now);
    const int32_t minutes = (offset < 0 ? -offset : offset) / SECONDS_PER_MINUTE;
    const posix_tz::CameraZone camera = posix_tz::cameraZone(currentRule, now);
    logger::transient("tz: now UTC%c%02ld:%02ld, the camera gets %d min%s", offset < 0 ? '-' : '+',
                      (long)(minutes / MINUTES_PER_HOUR), (long)(minutes % MINUTES_PER_HOUR),
                      camera.standardOffsetMinutes, camera.summerTime ? " + summer time" : "");
}

void logClock()
{
    if (zoneLost && !fileSystemReady)
        logger::transient("clock: the time zone was lost - the file system is damaged; the camera's clock is left "
                          "alone");
    else if (zoneLost)
        logger::transient("clock: the time zone was lost - the camera's clock is left alone until 'tz <zone>' "
                          "chooses one");
    else if (!current.clockOff)
        logger::transient("clock: on - the card sets the camera's clock and time zone ('tz') when it connects");
    else
        logger::transient("clock: off - the card leaves the camera's clock alone; set it in the camera's menu");
}

#ifdef GPXCAM_TEST_COMMANDS
void damageForTest()
{
    uint8_t data[tz_record::SIZE];
    tz_record::encode(current, data);
    data[tz_record::SIZE - 1] ^= 0xFF; // a byte of the CRC (tz_record.h)
    if (!fileSystemReady || !record_file::write(PATH, TEMP_PATH, data, sizeof(data))) {
        logger::line("tz: TEST - could not write %s", PATH);
        return;
    }
    logger::line("tz: TEST - %s written with a wrong checksum, read again as at a start", PATH);
    begin(true, false);
}
#endif

} // namespace tz_store
