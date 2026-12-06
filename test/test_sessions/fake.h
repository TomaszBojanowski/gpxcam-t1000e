// The fakes of the host tests of the state machines (pio test -e native_sessions): the test clock and
// loop, the log, the GPS, the sounds, the scanner, the stores, and a camera behind camera_link that
// answers as the S5II does (docs/PROTOCOL.md), or as an older-dialect camera. The real
// newer_session, older_session, pairing and link_control run against them.
// Made-up values only: the camera serial 12 34 56 78 9a, the card UUID of
// test/device_identity_vectors.txt, the position 5436.0000N 01900.0000E.
#pragma once

#include <stdint.h>

#include <string>
#include <vector>

#include <ble_gatt.h>

#include "camera_link.h"
#include "camera_list.h"
#include "link_policy.h"
#include "lumix.h"
#include "pairing_record.h"

namespace fake {

// ---- Clock and loop

constexpr uint32_t LOOP_STEP_MS = 10;

uint32_t now();
// Moves the clock on without running anything.
void advance(uint32_t ms);
// Runs the card's loop (the scanner, pairing, the link) for ms, LOOP_STEP_MS at a time.
void loop(uint32_t ms);
// Runs it until done() is true, at most timeoutMs; true if done.
bool loopUntil(bool (*done)(), uint32_t timeoutMs);
// Every fake back to its start, and the state machines idle: no camera, nothing logged, GPS off.
void reset();

// Moves the clock on LOOP_STEP_MS at a time for ms and calls poll() at each step (one session alone).
template <class Poll> void pollFor(uint32_t ms, Poll poll)
{
    for (uint32_t done = 0; done < ms; done += LOOP_STEP_MS) {
        advance(LOOP_STEP_MS);
        poll();
    }
}

// Polls a session (newer_session::poll, older_session::poll) on the test clock until it ends, at most
// 60 s; *tookMs: how long it ran. False if it still runs.
template <class Poll> bool runSession(Poll poll, uint32_t *tookMs = nullptr)
{
    const uint32_t start = now();
    bool running = true;
    while (running && now() - start < 60000) {
        advance(LOOP_STEP_MS);
        running = poll();
    }
    if (tookMs != nullptr)
        *tookMs = now() - start;
    return !running;
}

// ---- Log (logger::line and logger::transient)

bool logged(const char *part);
int loggedCount(const char *part);
std::string lineWith(const char *part); // the last line with part, empty without one
bool kept(const char *part); // a line with part that the card keeps in its history (logger::line)
int keptCount(const char *part);
// Lines longer than the 125 characters a line of the card can have (log.cpp cuts them).
int longLines();
// Lines kept in the history (logger::line) since the last clearLog().
int keptLines();
void clearLog();
// Prints the log, for a failing test.
void printLog();

// ---- GPS (gps.h)

extern bool gpsOn;
extern bool gpsFix; // the sky gives a fix: there is one FIX_AFTER_ON_MS after the GPS was switched on
// The GPS's first fix after it is switched on (a hot start, its backup supply on): 8-50 s on the card ("first fix
// N s after power on" in its log); the shortest.
constexpr uint32_t FIX_AFTER_ON_MS = 8000;
bool hasFix(); // a fix with fresh time and position now
// Loop steps until the GPS, switched on by the card, has its first fix (at most FIX_AFTER_ON_MS), and one more.
void waitForFix();
extern int gpsOffCount;
extern std::vector<std::string> gpsCommands; // the bodies gps::sendCommand() sent, e.g. "PAIR063,-1"

// ---- The button's pin (button.h)

extern bool buttonPressed;

// ---- Sounds (sound.h)

extern int pairingSounds;
extern int pairedSounds;
extern int refuseSounds;
extern int connectedSounds;
extern int disconnectedSounds;

// ---- Scanner (bluetooth.h)

extern bool bluetoothReady;
extern bool scanning;
extern bool scanForDump; // the scan is on only for a 'diag scan' run
extern int keptScanLines; // scan on/off lines that go into the history
extern uint16_t scanIntervalMs;
extern uint16_t scanWindowMs;
extern bool scanStartFails; // scanOn() starts nothing, as when the SoftDevice refuses the start
extern int scanStarts;      // scanOn() calls
// The test camera advertises in this state, as often as the S5II does in it; the scan hears an advertisement only
// within its window.
void advertise(uint8_t state, int8_t rssi = -50);
void stopAdvertising();
// Another LUMIX camera (its serial number ends in 9b) advertises too, until reset().
void advertiseOther(uint8_t state);

// ---- Stores (pairing_store.h, settings_store.h, tz_store.h)

extern pairing_record::Record record;
extern bool storeReady;
extern bool storeWritable;
extern bool saveOk;
extern link_policy::Updates updates;
extern bool clockOn;
extern bool zoneLost; // tz_store: the time zone file was damaged; the camera's clock is left alone
extern bool shutter;
// The record as after pairing the test camera in this dialect.
void pairCamera(uint8_t dialect);

// ---- The camera behind camera_link

extern const uint8_t SERIAL[lumix::SERIAL_LENGTH];

// Older: as the S5II, with the older characteristics too. OlderPlain: an older camera without the device
// identifier and name of the S5II's older dialect, with those it takes in the clear instead (lumix.h), and a
// CCCD after the location notify only (the time's next characteristic follows its value at once).
enum class Dialect { Newer, Older, OlderPlain };
enum class Answer { Connects, NoAnswer, NotEstablished, ConnectRefused }; // to a connect; the last: the SoftDevice's
enum class Request : uint8_t { None, Mtu, Service, Characteristics, Read, Write, Descriptors, Attributes,
                               ShutterService, ShutterCharacteristics };
enum class Descriptors { NoCccd, Cccd, CccdInSecondAnswer }; // after the GPS notify characteristic

// A request, and for Read and Write the value handle (0: any).
struct Trigger {
    Request request = Request::None;
    uint16_t handle = 0;
    uint8_t skip = 0; // the first `skip` requests that match go through
};

struct Camera {
    Dialect dialect = Dialect::Newer; // a newer camera has the older characteristics too (as the S5II)
    Answer answer = Answer::Connects;
    Trigger silent;       // gets no answer (the first `skip` do): its step times out
    Trigger disconnectAt; // the camera ends the connection on it, with disconnectReason
    uint8_t disconnectReason = 0x13;
    Trigger refuse; // a refused Write, Read or Service search, with refuseStatus
    Trigger deny;   // a request the SoftDevice does not make: camera_link returns false
    uint16_t refuseStatus = BLE_GATT_STATUS_ATTERR_WRITE_NOT_PERMITTED;
    bool knowsCard = true; // older dialect: 01 once the card wrote knownAfter, on knownOn
    uint16_t knownAfter = 0;       // 0: the device name of the camera's introduction (fake.h's value handles, below)
    uint16_t knownOn = 0x0052;     // OLDER_LOCATION_NOTIFY
    bool plainIdentifier = true;       // OlderPlain: has the identifier in the clear (false: neither identifier)
    bool plainWithoutResponse = false; // OlderPlain: its identifier and name can also be written without response
    bool largeGatt = false; // older: as many services and characteristics as the S5II (11 and 97), for its GATT list
    // Each attribute search answer comes this late with one attribute (0: at once, up to 12): a camera whose 16- and
    // 128-bit types alternate answers one at a time (a tester's S5: 18 s for its search).
    uint32_t attributeAnswerMs = 0;
    uint32_t closeMs = 0; // how long a close() takes to end the connection, at least CLOSE_MS (a tester's S5: over 2 s)
    Descriptors descriptors = Descriptors::NoCccd;
    // The shutter (docs/PROTOCOL.md): whether the camera has its service; what it answers on it to the two
    // enter commands (0xFF: nothing), and whether it has a CCCD after it, without which it does not answer.
    bool shutter = true;      // older dialect's
    bool newerShutter = true; // newer dialect's, in its service
    uint8_t shutterAnswers[2] = {lumix::SHUTTER_ANSWER_OK, lumix::SHUTTER_ANSWER_OK};
    bool shutterNeedsCccd = false;
    bool shutterCccdLate = false;        // the CCCD comes with the second descriptor answer
    bool shutterInParts = false;         // one characteristic of it in an answer
    bool shutterAnswerFirst = false;     // its answer arrives before the write response
    uint16_t shutterEnd = 0;             // the last handle of its service (0: SHUTTER_SERVICE_END)
    uint8_t shutterCommandProperties = camera_link::PROPERTY_WRITE;
    uint8_t shutterAnswerProperties = camera_link::PROPERTY_NOTIFY;
    uint8_t gpsNotify = camera_link::PROPERTY_NOTIFY; // the properties of its GPS notify characteristic
    uint8_t gpsMode = camera_link::PROPERTY_WRITE;    // of its GPS mode and location characteristics
    uint8_t location = camera_link::PROPERTY_WRITE;
    bool cameraReads = true; // older: has the camera's name and text (OlderPlain: and the key)
    uint16_t mtu = 57;       // what the S5II grants
    bool characteristicsInParts = false; // three in an answer, as a small MTU holds them
};
extern Camera camera;
// A report of this camera (SERIAL) in the given state, at -50 dBm, connectable: what a session starts with.
camera_list::Report cameraIn(uint8_t state);
// Milliseconds the clock moves on at every request to camera_link, as time passes on the card while it
// works through events (0: none).
extern uint32_t requestMs;
// Milliseconds after which an event can be read (0: at once): a camera that answers in a later loop step.
extern uint32_t answerMs;
// After close() the connection lasts until its Disconnected, at the next connection event: 48.75 ms apart
// with the card's parameters (camera_link.cpp), so this long (or answerMs, if longer).
constexpr uint32_t CLOSE_MS = 50;
// connect() to the connection (camera_link's handle and its Connected event): 30-500 ms with the S5II, measured on
// the card's console; the shortest.
constexpr uint32_t CONNECT_MS = 30;
bool connecting(); // connect() without its connection or close() yet: the SoftDevice starts no scan meanwhile

// The test camera's value handles.
constexpr uint16_t SERVICE_START = 0x0010;
constexpr uint16_t SERVICE_END = 0x0030;
constexpr uint16_t KEY = 0x0012;
constexpr uint16_t DEVICE_ID = 0x0014;
constexpr uint16_t APP_NAME = 0x0016;
constexpr uint16_t DEVICE_NAME = 0x0018;
constexpr uint16_t TIME = 0x001A;
constexpr uint16_t GPS_MODE = 0x001C;
constexpr uint16_t GPS_NOTIFY = 0x001E;
constexpr uint16_t LOCATION = 0x0022;
// The older dialect's service (its declaration; each characteristic's declaration is just before its value).
constexpr uint16_t OLDER_SERVICE = 0x0040;
constexpr uint16_t OLDER_KEY = 0x0042;
constexpr uint16_t OLDER_DEVICE_ID = 0x0044;
constexpr uint16_t OLDER_DEVICE_NAME = 0x0046;
constexpr uint16_t OLDER_CAMERA_NAME = 0x0048;
constexpr uint16_t OLDER_CAMERA_TEXT = 0x004A;
constexpr uint16_t OLDER_TIME = 0x004C;
constexpr uint16_t OLDER_TIME_NOTIFY = 0x004E;
constexpr uint16_t OLDER_LOCATION = 0x0050;
constexpr uint16_t OLDER_LOCATION_NOTIFY = 0x0052;
constexpr uint16_t OLDER_LOCATION_NOTIFY_CCCD = 0x0053; // OlderPlain
constexpr uint16_t OLDER_PLAIN_DEVICE_ID = 0x0056;
constexpr uint16_t OLDER_PLAIN_DEVICE_NAME = 0x0058;
// The shutter service, its command and answer characteristics and, if it has one, the answer's CCCD.
constexpr uint16_t SHUTTER_SERVICE = 0x0060;
constexpr uint16_t SHUTTER_COMMAND = 0x0062;
constexpr uint16_t SHUTTER_ANSWER = 0x0064;
constexpr uint16_t SHUTTER_ANSWER_CCCD = 0x0065;
constexpr uint16_t SHUTTER_SERVICE_END = 0x0066;
constexpr uint16_t SHUTTER_LATE_CCCD = 0x0066; // shutterCccdLate
// The newer dialect's, in its own service: the same characteristics, at other handles.
constexpr uint16_t NEWER_SHUTTER_COMMAND = 0x0026;
constexpr uint16_t NEWER_SHUTTER_ANSWER = 0x0028;
constexpr uint16_t NEWER_SHUTTER_ANSWER_CCCD = 0x0029;
constexpr uint16_t NEWER_SHUTTER_LATE_CCCD = 0x002A;
// The S5II's notifications 01 on two characteristics of its own while connected: one once right after connecting,
// the other every 30 s (0x0094 and 0x0046 on the S5II, docs/PROTOCOL.md); here at handles of the fake's layout.
constexpr uint16_t ONCE_NOTIFY = 0x0072;
constexpr uint16_t PERIODIC_NOTIFY = 0x0070;
constexpr uint32_t PERIODIC_NOTIFY_MS = 30000;
// The fake camera's part of each loop step: the newer camera's notifications above while a connection is up.
void cameraTick();
// The handles of the shutter in the dialect the test camera speaks.
uint16_t shutterCommandHandle();
uint16_t shutterAnswerHandle();
uint16_t shutterCccdHandle();
uint16_t shutterLateCccdHandle();
// "shutter service" or "newer shutter service": what findShutterService() asked for.
const char *shutterServiceAsked();

// The steps of an introduction after connecting, each started by its request: the camera can stay silent,
// disconnect or refuse at it.
struct Step {
    Request request;
    uint16_t handle;
    const char *name; // as the failure texts say it
};
inline constexpr Step NEWER_STEPS[] = {
    {Request::Mtu, 0, "MTU"},
    {Request::Service, 0, "service"},
    {Request::Characteristics, 0, "characteristics"},
    {Request::Read, KEY, "key"},
    {Request::Write, DEVICE_ID, "identifier"},
    {Request::Write, APP_NAME, "app name"},
    {Request::Write, DEVICE_NAME, "device name"},
    {Request::Write, TIME, "time"},
};
inline constexpr Step OLDER_STEPS[] = {
    {Request::Mtu, 0, "MTU"},
    {Request::Characteristics, 0, "characteristics"},
    {Request::Read, OLDER_KEY, "key"},
    {Request::Write, OLDER_DEVICE_ID, "identifier"},
    {Request::Write, OLDER_DEVICE_NAME, "device name"},
    {Request::Read, OLDER_CAMERA_NAME, "camera name"},
    {Request::Read, OLDER_CAMERA_TEXT, "camera text"},
    {Request::Write, OLDER_TIME, "time"},
};
// OlderPlain: the notifications first (as the older app), then the identity in the clear; the key only after
// the camera's name.
inline constexpr Step PLAIN_STEPS[] = {
    {Request::Mtu, 0, "MTU"},
    {Request::Characteristics, 0, "characteristics"},
    {Request::Descriptors, OLDER_TIME_NOTIFY + 1, "time notify descriptors"},
    {Request::Descriptors, OLDER_LOCATION_NOTIFY + 1, "location notify descriptors"},
    {Request::Write, OLDER_LOCATION_NOTIFY_CCCD, "location notify CCCD"},
    {Request::Write, OLDER_PLAIN_DEVICE_ID, "identifier"},
    {Request::Write, OLDER_PLAIN_DEVICE_NAME, "device name"},
    {Request::Read, OLDER_CAMERA_NAME, "camera name"},
    {Request::Read, OLDER_KEY, "key"},
    {Request::Read, OLDER_CAMERA_TEXT, "camera text"},
    {Request::Write, OLDER_TIME, "time"},
};
static_assert(Camera().knownAfter == 0 && Camera().knownOn == OLDER_LOCATION_NOTIFY, "the default 01");

// What the card asked camera_link, in order: "connect", "close", "mtu", "service", "characteristics",
// "older characteristics", "descriptors 001f", "attributes 0001", "read 0012", "write 001a", "write command 0056"
// (without response).
extern std::vector<std::string> requests;
// Every byte written to the shutter's command characteristic, in order.
extern std::vector<uint8_t> shutterWrites;
// The camera the last connect() was for.
extern camera_list::Report connectedTo;
// The bytes of the last write to a value handle (empty: none).
std::vector<uint8_t> written(uint16_t handle);
int askedCount(const char *request);
bool linkUp(); // a connection is open
// A connection is wanted: connect() and no close() since. A connection that comes up while none is
// wanted is closed by camera_link at once; one that is wanted belongs to a session or the link.
bool connectionWanted();
// The camera sends a notification, ends the connection, or an event does not fit camera_link's queue.
void notify(uint16_t handle, uint8_t value);
void notify(uint16_t handle, const std::vector<uint8_t> &data);
void endConnection(uint8_t reason);
void loseNextEvent();
// The camera asks for encryption (SecurityRequest), or a request gets no ATT answer for 30 s (GattTimeout).
void askForEncryption();
void gattTimeout();

} // namespace fake
