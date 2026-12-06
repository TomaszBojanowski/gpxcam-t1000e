// The fakes of the hardware modules the state machines use (fake.h): their functions as the card's
// headers declare them, with the state in namespace fake.
#include <Arduino.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "bluetooth.h"
#include "newer_session.h"
#include "fake.h"
#include "gps.h"
#include "link_control.h"
#include "log.h"
#include "older_session.h"
#include "pairing.h"
#include "pairing_store.h"
#include "settings_store.h"
#include "sound.h"
#include "tz_store.h"

namespace fake {

namespace {

uint32_t nowMs = 0;
bool fixSeen = false;  // the GPS had a fix since it was switched on
uint32_t lastFixMs = 0; // when, for gps::utcSinceFix()
uint32_t gpsOnAtMs = 0;  // gps::on()

struct LogLine {
    std::string text;
    bool kept; // logger::line (kept in the history) or logger::transient
};
std::vector<LogLine> logLines;
int tooLong = 0;
constexpr size_t CARD_TEXT_MAX = logger::TEXT_MAX;

// The test camera as the scan sees it.
camera_list::Entry seen = {};
camera_list::Entry other = {}; // advertiseOther()
bool advertising = false;
bool otherAdvertising = false;
uint8_t advertState = 0;
uint8_t otherState = 0;
uint32_t nextAdvertMs = 0;      // the test camera's next advertisement
uint32_t otherNextAdvertMs = 0; // the other camera's
uint32_t advDelaySeed = 1;
uint32_t scanStartedMs = 0;     // the scan's windows open from here (scanOn(), setScanTiming())
int8_t advertRssi = 0;

// The card UUID of test/device_identity_vectors.txt (made up).
const uint8_t CARD_UUID[lumix::UUID_LENGTH] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x46, 0x77,
                                               0x88, 0x99, 0xa1, 0xb2, 0xc3, 0xd4, 0xe5, 0xf6};

// As bluetooth.cpp's logCamera(): a camera seen for the first time since the scan started, or in another state,
// where the scan's scanOn() said.
bluetooth::LogTo camerasLogTo = bluetooth::LogTo::History;

void logCamera(const char *what)
{
    char serial[2 * lumix::SERIAL_LENGTH + 1];
    lumix::formatSerial(SERIAL, serial, sizeof(serial));
    char text[logger::LINE_MAX];
    snprintf(text, sizeof(text), "scan: camera %s %s: %s (%02x)", serial, what, lumix::stateName(advertState),
             advertState);
    if (camerasLogTo == bluetooth::LogTo::History)
        logger::line("%s", text);
    else
        logger::transient("%s", text);
}

// The S5II's advertising interval in each state, from 'diag scan' on the card (30 s with a 50 ms window every
// 100 ms): on (00) about 160 ms, switched off (06) about 1.3 s, in pairing mode (03) about 35 ms.
uint32_t advertIntervalMs(uint8_t state)
{
    switch (state) {
    case lumix::STATE_STANDBY:
        return 1300;
    case lumix::STATE_PAIRING:
        return 35;
    default:
        return 160;
    }
}

// advDelay: 0-10 ms added to each advertising interval (Core Vol 6, Part B, 4.4.2.2.1), made up the same way in every
// test run.
uint32_t advDelay()
{
    advDelaySeed = advDelaySeed * 1103515245u + 12345u;
    return (advDelaySeed >> 16) % 11;
}

// The scan hears an advertisement sent at this time: on, and within the window that opens at the start of each
// interval since the scan started (setScanTiming()).
bool heard(uint32_t atMs)
{
    return scanning && (atMs - scanStartedMs) % scanIntervalMs < scanWindowMs;
}

void sightCamera()
{
    if (!seen.used || seen.last.camera.state != advertState)
        logCamera(seen.used ? "changed" : "seen");
    seen.used = true;
    memcpy(seen.last.camera.serial, SERIAL, lumix::SERIAL_LENGTH);
    seen.last.camera.state = advertState;
    seen.last.rssi = advertRssi;
    seen.last.kind = advert_kind::Kind::Connectable;
    seen.lastSeenMs = nowMs;
}

void refreshScan()
{
    for (; (int32_t)(nowMs - otherNextAdvertMs) >= 0; otherNextAdvertMs += advertIntervalMs(otherState) + advDelay()) {
        if (otherAdvertising && heard(otherNextAdvertMs)) {
            other.used = true;
            other.last = cameraIn(otherState);
            other.last.camera.serial[lumix::SERIAL_LENGTH - 1]++;
            other.lastSeenMs = nowMs;
        }
    }
    if (seen.used && nowMs - seen.lastSeenMs >= camera_list::LOST_AFTER_MS)
        seen.used = false; // as camera_list: not seen for 30 s
    for (; (int32_t)(nowMs - nextAdvertMs) >= 0; nextAdvertMs += advertIntervalMs(advertState) + advDelay())
        if (advertising && heard(nextAdvertMs))
            sightCamera();
}

void addLine(const char *format, va_list args, bool kept)
{
    char text[512];
    vsnprintf(text, sizeof(text), format, args);
    if (strlen(text) > CARD_TEXT_MAX)
        tooLong++;
    logLines.push_back({text, kept});
}

} // namespace

bool gpsOn = false;
bool gpsFix = false;
int gpsOffCount = 0;
std::vector<std::string> gpsCommands;
bool buttonPressed = false;
int pairingSounds = 0;
int pairedSounds = 0;
int refuseSounds = 0;
int connectedSounds = 0;
int disconnectedSounds = 0;
bool bluetoothReady = true;
bool scanning = false;
bool scanForDump = false;
int keptScanLines = 0;
uint16_t scanIntervalMs = 100;
uint16_t scanWindowMs = 50;
bool scanStartFails = false;
int scanStarts = 0;
bool startFailureLogged = false;
pairing_record::Record record = {};
bool storeReady = true;
bool storeWritable = true;
bool saveOk = true;
link_policy::Updates updates = link_policy::Updates::Normal;
bool clockOn = true;
bool zoneLost = false;
bool shutter = false;

void resetCameraLink(); // fake_camera_link.cpp

uint32_t now()
{
    return nowMs;
}

bool hasFix()
{
    return gpsOn && gpsFix && nowMs - gpsOnAtMs >= FIX_AFTER_ON_MS;
}

void waitForFix()
{
    loopUntil(hasFix, FIX_AFTER_ON_MS + LOOP_STEP_MS);
    loop(LOOP_STEP_MS); // the card's next loop step sees it
}

void advance(uint32_t ms)
{
    nowMs += ms;
}

void loop(uint32_t ms)
{
    for (uint32_t done = 0; done < ms; done += LOOP_STEP_MS) {
        nowMs += LOOP_STEP_MS;
        if (hasFix()) {
            fixSeen = true;
            lastFixMs = nowMs;
        }
        refreshScan();
        cameraTick();
        pairing::poll();
        link_control::poll();
    }
}

bool loopUntil(bool (*done)(), uint32_t timeoutMs)
{
    for (uint32_t waited = 0; waited < timeoutMs; waited += LOOP_STEP_MS) {
        if (done())
            return true;
        loop(LOOP_STEP_MS);
    }
    return done();
}

void reset()
{
    pairing::stop(false);
    link_control::stop(false);
    newer_session::cancel();
    older_session::cancel();
    newer_session::forgetHandles("test reset");
    nowMs += 3600000; // past every hold and pause of the last test
    pairing::poll();  // releases a GPS hold
    logLines.clear();
    tooLong = 0;
    seen = {};
    other = {};
    advertising = false;
    otherAdvertising = false;
    nextAdvertMs = nowMs;
    otherNextAdvertMs = nowMs;
    advDelaySeed = 1;
    scanStartedMs = nowMs;
    gpsOn = false;
    gpsFix = false;
    fixSeen = false;
    gpsOffCount = 0;
    gpsCommands.clear();
    buttonPressed = false;
    pairingSounds = 0;
    pairedSounds = 0;
    refuseSounds = 0;
    connectedSounds = 0;
    disconnectedSounds = 0;
    bluetoothReady = true;
    scanning = false;
    scanForDump = false;
    keptScanLines = 0;
    scanIntervalMs = 100;
    scanWindowMs = 50;
    scanStartFails = false;
    scanStarts = 0;
    startFailureLogged = false;
    record = {};
    memcpy(record.uuid, CARD_UUID, sizeof(record.uuid));
    storeReady = true;
    storeWritable = true;
    saveOk = true;
    updates = link_policy::Updates::Normal;
    clockOn = true;
    zoneLost = false;
    shutter = false;
    resetCameraLink();
}

bool logged(const char *part)
{
    return loggedCount(part) > 0;
}

int keptCount(const char *part)
{
    int count = 0;
    for (const LogLine &line : logLines)
        count += line.kept && line.text.find(part) != std::string::npos;
    return count;
}

bool kept(const char *part)
{
    return keptCount(part) > 0;
}

int loggedCount(const char *part)
{
    int count = 0;
    for (const LogLine &line : logLines)
        count += line.text.find(part) != std::string::npos;
    return count;
}

std::string lineWith(const char *part)
{
    std::string found;
    for (const LogLine &line : logLines)
        if (line.text.find(part) != std::string::npos)
            found = line.text;
    return found;
}

int keptLines()
{
    int count = 0;
    for (const LogLine &line : logLines)
        count += line.kept;
    return count;
}

int longLines()
{
    return tooLong;
}

void clearLog()
{
    logLines.clear();
}

void printLog()
{
    for (const LogLine &line : logLines)
        printf("%s %s\n", line.kept ? "[log]" : "[   ]", line.text.c_str());
}

void advertise(uint8_t state, int8_t rssi)
{
    advertising = true;
    advertState = state;
    advertRssi = rssi;
}

void advertiseOther(uint8_t state)
{
    otherAdvertising = true;
    otherState = state;
}

void stopAdvertising()
{
    advertising = false;
}

void pairCamera(uint8_t dialect)
{
    record.paired = true;
    memcpy(record.serial, SERIAL, sizeof(record.serial));
    record.dialect = dialect;
}

} // namespace fake

uint32_t millis()
{
    return fake::now();
}

int digitalRead(int)
{
    return fake::buttonPressed ? HIGH : 0;
}

void pinMode(int, int) {}

namespace logger {

void line(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    fake::addLine(fmt, args, true);
    va_end(args);
}

void transient(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    fake::addLine(fmt, args, false);
    va_end(args);
}

} // namespace logger

namespace gps {

void on()
{
    if (fake::gpsOn)
        return; // as gps.cpp: already on
    fake::gpsOnAtMs = fake::now();
    fake::gpsOn = true;
    fake::fixSeen = false; // as gps.cpp: a GPS switched on again forgets the last fix
}

void off()
{
    fake::gpsOn = false;
    fake::gpsOffCount++;
}

bool isOn()
{
    return fake::gpsOn;
}

bool utcNow(int64_t *unixSeconds)
{
    if (!fake::hasFix())
        return false;
    *unixSeconds = 1791930000 + fake::now() / 1000; // a made-up moment in 2026
    return true;
}

bool utcSinceFix(uint32_t maxAgeMs, int64_t *unixSeconds, uint32_t *ageMs)
{
    const uint32_t age = fake::now() - fake::lastFixMs;
    if (!fake::fixSeen || age > maxAgeMs)
        return false;
    *unixSeconds = 1791930000 + fake::now() / 1000;
    *ageMs = age;
    return true;
}

void sendCommand(const char *body, bool)
{
    fake::gpsCommands.push_back(body);
}

bool position(int32_t *latitudeE7, int32_t *longitudeE7, int32_t *altitudeDm)
{
    if (!fake::hasFix())
        return false;
    *latitudeE7 = 546000000; // 5436.0000N
    *longitudeE7 = 190000000; // 01900.0000E
    *altitudeDm = 100;
    return true;
}

} // namespace gps

namespace sound {

void playRefuse(Kind)
{
    fake::refuseSounds++;
}

void playPairing()
{
    fake::pairingSounds++;
}

void playPaired()
{
    fake::pairedSounds++;
}

void playConnected()
{
    fake::connectedSounds++;
}

void playDisconnected()
{
    fake::disconnectedSounds++;
}

} // namespace sound

namespace bluetooth {

bool ready()
{
    return fake::bluetoothReady;
}

void scanOn(LogTo logTo)
{
    fake::scanStarts++;
    if (fake::scanStartFails || fake::connecting()) { // as bluetooth::scanOn(): once until a scan starts
        if (!fake::startFailureLogged)
            logger::line("scan: could not start (tried again quietly until it starts)");
        fake::startFailureLogged = true;
        return;
    }
    fake::startFailureLogged = false;
    if (logTo == LogTo::History)
        fake::keptScanLines++;
    fake::camerasLogTo = logTo;
    fake::scanning = true;
    fake::scanStartedMs = fake::now();
    fake::scanForDump = false;
    fake::seen.used = false; // as bluetooth::scanOn(): the camera list starts empty
    fake::other.used = false;
}

void scanOff(LogTo logTo)
{
    if (fake::scanning && logTo == LogTo::History)
        fake::keptScanLines++;
    fake::scanning = false;
}

bool scanning()
{
    return fake::scanning;
}

bool scanForDumpOnly()
{
    return fake::scanning && fake::scanForDump;
}

// As bluetooth.cpp: the scan restarts with its new timing.
bool setScanTiming(uint16_t intervalMs, uint16_t windowMs)
{
    fake::scanIntervalMs = intervalMs;
    fake::scanWindowMs = windowMs;
    fake::scanStartedMs = fake::now();
    return true;
}

void setNormalScanTiming()
{
    setScanTiming(100, 50); // bluetooth.cpp: SCAN_INTERVAL_MS, SCAN_WINDOW_MS
}

const camera_list::Entry *camera(size_t i)
{
    if (i == 0 && fake::seen.used)
        return &fake::seen;
    return i == 1 && fake::other.used ? &fake::other : nullptr;
}

} // namespace bluetooth

namespace tz_store {

const posix_tz::Rule &rule()
{
    static posix_tz::Rule utc;
    static const bool parsed = posix_tz::parse("UTC0", &utc);
    (void)parsed;
    return utc;
}

bool clockOn()
{
    return fake::clockOn;
}

bool lost()
{
    return fake::zoneLost;
}

bool setsClock()
{
    return fake::clockOn && !fake::zoneLost; // as tz_store.cpp
}

} // namespace tz_store

namespace settings_store {

link_policy::Updates updates()
{
    return fake::updates;
}

bool shutter()
{
    return fake::shutter;
}

} // namespace settings_store

namespace pairing_store {

bool ready()
{
    return fake::storeReady;
}

bool writable()
{
    return fake::storeWritable;
}

const pairing_record::Record &record()
{
    return fake::record;
}

bool saveCamera(const uint8_t serial[lumix::SERIAL_LENGTH], uint8_t dialect)
{
    if (!fake::storeWritable || !fake::saveOk) // as pairing_store.cpp: nothing without a writable file system
        return false;
    memcpy(fake::record.serial, serial, sizeof(fake::record.serial));
    fake::record.paired = true;
    fake::record.dialect = dialect;
    return true;
}

} // namespace pairing_store
