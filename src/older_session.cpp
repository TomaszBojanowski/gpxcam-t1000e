#include "older_session.h"

#include <ble_gatt.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "camera_connection.h"
#include "camera_link.h"
#include "device_identity.h"
#include "log.h"
#include "lumix.h"
#include "tz_store.h"

// The order and byte formats come from a capture of the older Panasonic app with the S5II (lumix.h).

namespace {

// Waiting for the camera's 01 (lumix::OLDER_KNOWN). Pairing: the camera waits for the one-time
// Wi-Fi step, so 300 s leaves time for a computer to join its network and send it. A lasting
// connection: the camera that already knows the card sends 01 right after the device name.
constexpr uint32_t KNOWN_WAIT_PAIR_MS = 300000;
constexpr uint32_t KNOWN_WAIT_CONNECT_MS = 15000;
// A camera that waits for the Wi-Fi step takes its time up to KNOWN_WAIT_PAIR_MS after the card introduced
// itself, when the user may have carried the card indoors to the computer and the GPS lost its fix. The
// time of the last fix then counts (gps::utcSinceFix(): millis() on the 32 kHz crystal, a few ms in 10 min)
// for at most this long.
constexpr uint32_t TIME_FROM_FIX_MAX_MS = 600000;

constexpr uint16_t FIRST_HANDLE = 0x0001;
constexpr uint16_t LAST_HANDLE = 0xFFFF;

// The name the camera shows and the computer registers over Wi-Fi; the same on both channels.

enum class Step { Idle, Connecting, Mtu, Characteristics, Descriptors, Notifications, Key, DeviceId, DeviceName,
                  CameraName, CameraText, ListAttributes, ListDeclarations, WaitKnown, Time, TimeAgain, Done };

Step step = Step::Idle; // the time limit of each step: camera_connection
bool keepOpen = false; // true: the connection goes to the caller once the camera accepts (the link)
uint8_t cardUuid[lumix::UUID_LENGTH];
uint16_t handles[camera_link::OLDER_CHARACTERISTIC_COUNT];
uint8_t properties[camera_link::OLDER_CHARACTERISTIC_COUNT]; // camera_link PROPERTY_* bits
// The camera has no OLDER_DEVICE_ID: the introduction in the clear (lumix.h). The older app then turns the
// notifications on first, where the camera has a CCCD (the S5II has none), the time's and the location's.
bool inTheClear = false;
const camera_link::OlderCharacteristic NOTIFY_CHARACTERISTICS[] = {camera_link::OLDER_TIME_NOTIFY,
                                                                   camera_link::OLDER_LOCATION_NOTIFY};
size_t notifyIndex = 0; // the one whose CCCD is being found or written
uint8_t key[lumix::KEY_LENGTH];
bool knownByLocationNotify = false;
bool knownByTimeNotify = false;
bool timeFromFixLogged = false; // "the time of the fix ... ago" said once per session

// The data of the write in progress; the SoftDevice may read it until WriteDone.
uint8_t txData[device_identity::FIELD_LENGTH];
static_assert(lumix::TIME_LENGTH <= sizeof(txData), "every write fits txData");
static_assert(__builtin_strlen(camera_connection::DEVICE_NAME) <= sizeof(txData), "the name in the clear too");

const char *const CHARACTERISTIC_NAMES[camera_link::OLDER_CHARACTERISTIC_COUNT] = {
    "key", "identifier", "device name", "camera name", "camera text", "time", "time notify", "location",
    "location notify", "identifier", "device name"};

// A step of the connection: kept in the 'log' history while pairing (log.h keeps a whole older pairing),
// only sent in a lasting connection, whose start and end the link keeps (the events of a walk).
__attribute__((format(printf, 1, 2))) void logStep(const char *fmt, ...)
{
    char text[logger::TEXT_MAX + 1]; // what a line of the log holds
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    if (keepOpen)
        logger::transient("%s", text);
    else
        logger::line("%s", text);
}

const char *stepName(Step s)
{
    switch (s) {
    case Step::Idle:
        return "idle";
    case Step::Connecting:
        return "connect";
    case Step::Mtu:
        return "MTU";
    case Step::Characteristics:
        return "characteristics";
    case Step::Descriptors:
        return "descriptors";
    case Step::Notifications:
        return "notifications";
    case Step::Key:
        return "key";
    case Step::DeviceId:
        return "identifier";
    case Step::DeviceName:
        return "device name";
    case Step::CameraName:
        return "camera name";
    case Step::CameraText:
        return "camera text";
    case Step::ListAttributes:
    case Step::ListDeclarations:
        return "GATT list";
    case Step::WaitKnown:
        return "waiting for 01";
    case Step::Time:
        return "time";
    case Step::TimeAgain:
        return "time again";
    case Step::Done:
        return "accepted";
    }
    return "?";
}

void enter(Step next, uint32_t limitMs)
{
    step = next;
    camera_connection::enter(limitMs);
}

// Ends the session for this reason, with the failure text. Disconnects; the pending event is ignored.
void end(session_end::Reason reason, const char *format, va_list args)
{
    camera_connection::setFailureV(format, args);
    camera_connection::setEndReason(reason);
    camera_link::close();
    step = Step::Idle;
    camera_connection::release();
}

void endWith(session_end::Reason reason, const char *format, ...) __attribute__((format(printf, 2, 3)));
void endWith(session_end::Reason reason, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    end(reason, format, args);
    va_end(args);
}

// Ends the session with a connection problem (Failed).
void fail(const char *format, ...) __attribute__((format(printf, 1, 2)));
void fail(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    end(session_end::Reason::Failed, format, args);
    va_end(args);
}

bool found(camera_link::OlderCharacteristic which)
{
    return handles[which] != 0;
}

// As Android writes for the older app: without response where the characteristic allows that.
void startWrite(camera_link::OlderCharacteristic which, size_t length, Step next)
{
    const bool withResponse = (properties[which] & camera_link::PROPERTY_WRITE_NO_RESPONSE) == 0;
    if (!camera_link::write(handles[which], txData, (uint16_t)length, withResponse)) {
        fail("%s: write refused by the SoftDevice", CHARACTERISTIC_NAMES[which]);
        return;
    }
    enter(next, camera_link::REQUEST_TIMEOUT_MS);
}

void startRead(camera_link::OlderCharacteristic which, Step next)
{
    if (!camera_link::read(handles[which])) {
        fail("%s: read refused by the SoftDevice", CHARACTERISTIC_NAMES[which]);
        return;
    }
    enter(next, camera_link::REQUEST_TIMEOUT_MS);
}

// The time of this moment with the zone of 'tz', into txData; without a fresh GPS time the time of the
// last fix (TIME_FROM_FIX_MAX_MS). False without either.
bool makeTimePacket()
{
    camera_connection::TimeSource source;
    if (!camera_connection::timePacket(TIME_FROM_FIX_MAX_MS, txData, &source))
        return false;
    if (source.fromLastFix && !timeFromFixLogged) {
        logStep("older: no fresh GPS time - the time of the fix %lu s ago",
                     (unsigned long)(source.fixAgeMs / 1000));
        timeFromFixLogged = true;
    }
    return true;
}

// The camera took the card. The connection stays open: pairing cancels after Accepted, and a lasting
// connection goes to the caller (poll()).
void accept()
{
    logStep("older: the camera took the card");
    camera_connection::setEndReason(session_end::Reason::Accepted);
    step = Step::Done;
}

void writeTime(Step next)
{
    if (!makeTimePacket()) {
        fail("time: no GPS time any more");
        return;
    }
    startWrite(camera_link::OLDER_TIME, lumix::TIME_LENGTH, next);
}

// After the introduction and the camera reads: the time once the camera has said 01. A lasting
// connection with the clock off ('clock off') writes none.
void afterKnown()
{
    logStep("older: the camera knows the card (01 on %s)",
                 knownByLocationNotify && knownByTimeNotify ? "both notify characteristics"
                 : knownByLocationNotify                    ? "the location notify"
                                                            : "the time notify");
    if (keepOpen && !tz_store::clockOn()) {
        logStep("older: clock off - no time written");
        accept();
        return;
    }
    writeTime(Step::Time);
}

// At the first pairing a computer (the gpxcam card app) does the one-time Wi-Fi step: it registers
// this same identity and device name over the camera's Wi-Fi network while the user joins that
// network by hand from the camera's screen. Sent in a line the app reads as it comes, and not kept in
// the history ('log', Copy log): the app that resumes a pairing builds the identity from the card's
// UUID in 'p' (docs/page.js olderIdentity()). Only for pairing - a lasting connection needs no Wi-Fi step.
void logAppRegistration()
{
    uint8_t seed[device_identity::SEED_LENGTH];
    device_identity::cardSeed(cardUuid, seed);
    char identity[device_identity::TEXT_LENGTH + 1];
    if (device_identity::identityText(seed, identity, sizeof(identity)) == 0) {
        logger::line("older: the identity text for the app could not be built");
        return;
    }
    logger::transient("older: app register identity %s name %s", identity, camera_connection::DEVICE_NAME);
}

uint32_t knownWaitMs()
{
    return keepOpen ? KNOWN_WAIT_CONNECT_MS : KNOWN_WAIT_PAIR_MS;
}

void continueAfterIntroduction()
{
    if (knownByLocationNotify || knownByTimeNotify)
        afterKnown();
    else
        enter(Step::WaitKnown, knownWaitMs());
}

// ---- The camera's GATT list: once per pairing, in 'log' and Copy log, for whoever helps with a camera that does
// not pair. UUIDs in full (Copy log leaves 32 hex digits as they are), properties and CCCDs; no values.

// Room for a camera as large as the S5II (11 services, 97 characteristics) and more.
constexpr size_t MAX_LISTED = 128;
constexpr size_t MAX_LISTED_CCCDS = 32;
// Characteristic properties (Bluetooth Core Vol 3, Part G, 3.3.1.1), shown as r, w, c (without response), n, i.
constexpr uint8_t PROPERTY_BITS[] = {0x02, 0x08, 0x04, 0x10, 0x20};
constexpr char PROPERTY_LETTERS[] = "rwcni";
static_assert(sizeof(PROPERTY_BITS) + 1 == sizeof(PROPERTY_LETTERS), "a letter for each property");

bool listArmed = false; // a pairing began: its first introduction lists
camera_link::FoundAttribute listed[MAX_LISTED]; // the declarations, in handle order
size_t listedCount = 0;
size_t listIndex = 0; // the declaration being read
uint16_t listedCccds[MAX_LISTED_CCCDS];
size_t listedCccdCount = 0;
unsigned listedServices = 0;
unsigned listedCharacteristics = 0;
// The list waits for nothing the camera needs: 01 during it pauses it for the time, and the rest follows before the
// pairing ends. A failed introduction (a characteristic not there, a refusal) ends once listed.
bool listPaused = false;
uint16_t listResumeFrom = 0; // the next attribute search; 0: the declarations, from listIndex
bool timeWritten = false;    // pairing: the camera has the time, so the list's end accepts the card
session_end::Reason endAfterListReason = session_end::Reason::Failed;
char endAfterList[48] = ""; // why the attempt ends once listed; empty: it goes on

// A UUID as ATT sends it (little-endian), in the usual order without dashes: 4 or 32 hex digits.
void formatUuid(const uint8_t *data, size_t length, char *out, size_t size)
{
    out[0] = '\0';
    for (size_t i = 0; i < length && 2 * i + 2 < size; i++)
        snprintf(out + 2 * i, size - 2 * i, "%02x", data[length - 1 - i]);
}

// A CCCD between this value and the next declaration belongs to it.
bool hasCccd(uint16_t valueHandle)
{
    const uint32_t next = listIndex + 1 < listedCount ? listed[listIndex + 1].handle : LAST_HANDLE + 1u;
    for (size_t i = 0; i < listedCccdCount; i++)
        if (listedCccds[i] > valueHandle && listedCccds[i] < next)
            return true;
    return false;
}

void endList(const char *cutShort)
{
    if (cutShort != nullptr)
        logStep("gatt: list cut short - %s", cutShort);
    logStep("gatt: %u service%s, %u characteristic%s", listedServices, listedServices == 1 ? "" : "s",
            listedCharacteristics, listedCharacteristics == 1 ? "" : "s");
    if (endAfterList[0] != '\0')
        endWith(endAfterListReason, "%s", endAfterList);
    else if (timeWritten)
        accept();
    else
        continueAfterIntroduction();
}

void readNextDeclaration()
{
    if (listIndex >= listedCount) {
        endList(nullptr);
        return;
    }
    if (!camera_link::read(listed[listIndex].handle)) {
        endList("a read refused by the SoftDevice");
        return;
    }
    enter(Step::ListDeclarations, camera_link::REQUEST_TIMEOUT_MS);
}

void findListAttributes(uint16_t from)
{
    if (!camera_link::findAttributes(from, LAST_HANDLE))
        endList("the search refused by the SoftDevice");
    else
        enter(Step::ListAttributes, camera_link::REQUEST_TIMEOUT_MS);
}

void startList()
{
    listArmed = false;
    listedCount = listedCccdCount = listIndex = 0;
    listedServices = listedCharacteristics = 0;
    findListAttributes(FIRST_HANDLE);
}

void resumeList()
{
    listPaused = false;
    if (listResumeFrom != 0)
        findListAttributes(listResumeFrom);
    else
        readNextDeclaration();
}

// Between two requests of the list: 01 has come, so the time goes first (afterTimeWritten() resumes the list).
bool pauseListForTime(uint16_t resumeFrom)
{
    if ((!knownByLocationNotify && !knownByTimeNotify) || timeWritten || endAfterList[0] != '\0')
        return false;
    listPaused = true;
    listResumeFrom = resumeFrom;
    afterKnown();
    return true;
}

// Pairing: the camera has the time. The list follows if this pairing has none yet or it paused for the time;
// its end accepts the card.
void afterTimeWritten()
{
    timeWritten = true;
    if (listPaused)
        resumeList();
    else if (listArmed)
        startList();
    else
        accept();
}

// A failed introduction: the list first if this pairing has none yet (or it paused), then the end.
bool endAfterListing(session_end::Reason reason, const char *format, ...) __attribute__((format(printf, 2, 3)));
bool endAfterListing(session_end::Reason reason, const char *format, ...)
{
    if (keepOpen || (!listArmed && !listPaused))
        return false;
    va_list args;
    va_start(args, format);
    vsnprintf(endAfterList, sizeof(endAfterList), format, args);
    va_end(args);
    endAfterListReason = reason;
    if (listPaused)
        resumeList();
    else
        startList();
    return true;
}

// ATT "attribute not found" ends the search; so does reaching the last handle, or a full list.
void onAttributes(const camera_link::Event &event)
{
    for (uint8_t i = 0; i < event.attributes.count; i++) {
        const camera_link::FoundAttribute &found = event.attributes.list[i];
        if (found.kind == camera_link::AttributeKind::Cccd) {
            if (listedCccdCount < MAX_LISTED_CCCDS)
                listedCccds[listedCccdCount++] = found.handle;
        } else if (listedCount < MAX_LISTED) {
            listed[listedCount++] = found;
        }
    }
    const uint16_t last = event.attributes.lastHandle;
    const bool more = event.status == BLE_GATT_STATUS_SUCCESS && last != 0 && last < LAST_HANDLE &&
                      listedCount < MAX_LISTED;
    if (pauseListForTime(more ? last + 1 : 0))
        return;
    if (more)
        findListAttributes(last + 1);
    else
        readNextDeclaration();
}

// A service declaration holds its UUID; a characteristic's its properties, value handle and UUID (3.3.1).
void onDeclaration(const camera_link::Event &event)
{
    const camera_link::FoundAttribute &found = listed[listIndex];
    const uint8_t *data = event.read.data;
    const size_t length = event.read.length;
    char uuid[2 * lumix::UUID_LENGTH + 1];
    if (event.status != BLE_GATT_STATUS_SUCCESS) {
        logStep("gatt: %04x not read (GATT 0x%04x)", found.handle, event.status);
    } else if (found.kind == camera_link::AttributeKind::Service && (length == 2 || length == lumix::UUID_LENGTH)) {
        formatUuid(data, length, uuid, sizeof(uuid));
        logStep("gatt: service %04x %s", found.handle, uuid);
        listedServices++;
    } else if (found.kind == camera_link::AttributeKind::Characteristic &&
               (length == 5 || length == 3 + lumix::UUID_LENGTH)) {
        char properties[sizeof(PROPERTY_LETTERS)];
        for (size_t i = 0; i < sizeof(PROPERTY_BITS); i++)
            properties[i] = (data[0] & PROPERTY_BITS[i]) != 0 ? PROPERTY_LETTERS[i] : '-';
        properties[sizeof(PROPERTY_BITS)] = '\0';
        const uint16_t valueHandle = (uint16_t)(data[1] | data[2] << 8);
        formatUuid(data + 3, length - 3, uuid, sizeof(uuid));
        logStep("gatt: %04x %s %s%s", valueHandle, properties, uuid, hasCccd(valueHandle) ? " cccd" : "");
        listedCharacteristics++;
    } else {
        logStep("gatt: %04x %u bytes", found.handle, (unsigned)length);
    }
    listIndex++;
    if (!pauseListForTime(0))
        readNextDeclaration();
}

// After the introduction: while the camera waits for the Wi-Fi step (the app starts it on the line below), the
// GATT list if this pairing has none yet, then 01. A camera that already sent 01 gets the time first.
void waitForKnown()
{
    const bool known = knownByLocationNotify || knownByTimeNotify;
    if (!known) {
        logStep("older: introduced - waiting up to %lu s for the camera's 01%s", (unsigned long)(knownWaitMs() / 1000),
                keepOpen ? "" : " (the camera now waits for the Wi-Fi step)");
        if (!keepOpen)
            logAppRegistration();
    }
    if (listArmed && !keepOpen && !known) {
        startList();
        return;
    }
    continueAfterIntroduction();
}

void readCameraText()
{
    if (found(camera_link::OLDER_CAMERA_TEXT))
        startRead(camera_link::OLDER_CAMERA_TEXT, Step::CameraText);
    else
        waitForKnown();
}

// In the clear the key comes after the camera's name and serves only the camera's text (lumix.h).
void readKeyInTheClear()
{
    if (found(camera_link::OLDER_KEY))
        startRead(camera_link::OLDER_KEY, Step::Key);
    else
        readCameraText();
}

void readCameraName()
{
    if (found(camera_link::OLDER_CAMERA_NAME))
        startRead(camera_link::OLDER_CAMERA_NAME, Step::CameraName);
    else
        readCameraText();
}

void writeDeviceName()
{
    if (!device_identity::nameField(camera_connection::DEVICE_NAME, key, txData)) {
        fail("device name: could not be built");
        return;
    }
    startWrite(camera_link::OLDER_DEVICE_NAME, device_identity::FIELD_LENGTH, Step::DeviceName);
}

void writePlainDeviceName()
{
    const size_t length = __builtin_strlen(camera_connection::DEVICE_NAME);
    memcpy(txData, camera_connection::DEVICE_NAME, length);
    startWrite(camera_link::OLDER_PLAIN_DEVICE_NAME, length, Step::DeviceName);
}

void writePlainDeviceId()
{
    uint8_t seed[device_identity::SEED_LENGTH]; // the same as the computer registers over Wi-Fi
    device_identity::cardSeed(cardUuid, seed);
    device_identity::identityBytes(seed, txData);
    startWrite(camera_link::OLDER_PLAIN_DEVICE_ID, device_identity::IDENTITY_LENGTH, Step::DeviceId);
}

// The next notify characteristic's CCCD, from `from` up to the next characteristic; after the last, the identity.
void findCccd(uint16_t from)
{
    if (!camera_link::findDescriptors(from, LAST_HANDLE))
        fail("descriptors: request refused");
    else
        enter(Step::Descriptors, camera_link::REQUEST_TIMEOUT_MS);
}

void nextNotifyCharacteristic()
{
    constexpr size_t count = sizeof(NOTIFY_CHARACTERISTICS) / sizeof(NOTIFY_CHARACTERISTICS[0]);
    while (notifyIndex < count && !found(NOTIFY_CHARACTERISTICS[notifyIndex]))
        notifyIndex++;
    if (notifyIndex == count)
        writePlainDeviceId();
    else
        findCccd(handles[NOTIFY_CHARACTERISTICS[notifyIndex]] + 1);
}

// Descriptors follow the value until the next characteristic (camera_link.cpp addDescriptors()).
void onDescriptors(const camera_link::Event &event)
{
    const camera_link::OlderCharacteristic which = NOTIFY_CHARACTERISTICS[notifyIndex];
    const uint16_t last = event.descriptors.lastHandle;
    if (event.descriptors.cccdHandle != 0) {
        const bool indicate = (properties[which] & camera_link::PROPERTY_NOTIFY) == 0;
        memcpy(txData, indicate ? camera_link::CCCD_INDICATIONS : camera_link::CCCD_NOTIFICATIONS,
               sizeof(camera_link::CCCD_NOTIFICATIONS));
        if (!camera_link::write(event.descriptors.cccdHandle, txData, sizeof(camera_link::CCCD_NOTIFICATIONS)))
            fail("%s CCCD: write refused by the SoftDevice", CHARACTERISTIC_NAMES[which]);
        else
            enter(Step::Notifications, camera_link::REQUEST_TIMEOUT_MS);
        return;
    }
    if (event.status == BLE_GATT_STATUS_SUCCESS && !event.descriptors.nextCharacteristic && last != 0 &&
        last < LAST_HANDLE) {
        findCccd(last + 1);
        return;
    }
    logStep("older: no CCCD on the %s", CHARACTERISTIC_NAMES[which]);
    notifyIndex++;
    nextNotifyCharacteristic();
}

// The older app does not wait for its CCCD writes either: a refusal does not end the introduction.
void onNotificationsWritten(const camera_link::Event &event)
{
    const camera_link::OlderCharacteristic which = NOTIFY_CHARACTERISTICS[notifyIndex];
    if (event.status == BLE_GATT_STATUS_SUCCESS)
        logStep("older: %s on", CHARACTERISTIC_NAMES[which]);
    else
        logStep("older: %s refused (GATT 0x%04x) - going on", CHARACTERISTIC_NAMES[which], event.status);
    notifyIndex++;
    nextNotifyCharacteristic();
}

void writeDeviceId()
{
    uint8_t seed[device_identity::SEED_LENGTH]; // the same as the computer registers over Wi-Fi
    device_identity::cardSeed(cardUuid, seed);
    uint8_t identity[device_identity::IDENTITY_LENGTH];
    device_identity::identityBytes(seed, identity);
    device_identity::identityField(identity, key, txData);
    startWrite(camera_link::OLDER_DEVICE_ID, device_identity::FIELD_LENGTH, Step::DeviceId);
}

// In the order of camera_link::OlderCharacteristic, the last two (in the clear) on a line of their own as
// one line of the log holds no more; 0000 = not found.
void logHandles()
{
    static_assert(camera_link::OLDER_CHARACTERISTIC_COUNT == 11, "nine handles in the first line, two in the second");
    logStep("older: handles (key id name cam-name cam-text time time-ntf loc loc-ntf): "
                 "%04x %04x %04x %04x %04x %04x %04x %04x %04x",
                 handles[0], handles[1], handles[2], handles[3], handles[4], handles[5], handles[6], handles[7],
                 handles[8]);
    logStep("older: handles in the clear (id name): %04x %04x", handles[camera_link::OLDER_PLAIN_DEVICE_ID],
            handles[camera_link::OLDER_PLAIN_DEVICE_NAME]);
}

void onCharacteristics(const camera_link::Event &event)
{
    for (uint8_t i = 0; i < event.characteristics.olderCount; i++) {
        const camera_link::FoundOlderCharacteristic &entry = event.characteristics.olderList[i];
        if (entry.which < camera_link::OLDER_CHARACTERISTIC_COUNT && handles[entry.which] == 0) {
            handles[entry.which] = entry.valueHandle;
            properties[entry.which] = entry.properties;
        }
    }
    // ATT "attribute not found" ends the discovery; so does reaching the last handle.
    const uint16_t last = event.characteristics.lastHandle;
    if (event.status == BLE_GATT_STATUS_SUCCESS && last != 0 && last < LAST_HANDLE) {
        if (!camera_link::findOlderCharacteristics(last + 1, LAST_HANDLE))
            fail("characteristics: request refused");
        else
            enter(Step::Characteristics, camera_link::REQUEST_TIMEOUT_MS);
        return;
    }
    logHandles();
    inTheClear = !found(camera_link::OLDER_DEVICE_ID) && found(camera_link::OLDER_PLAIN_DEVICE_ID);
    const camera_link::OlderCharacteristic withKey[] = {camera_link::OLDER_KEY, camera_link::OLDER_DEVICE_ID,
                                                        camera_link::OLDER_DEVICE_NAME, camera_link::OLDER_TIME,
                                                        camera_link::OLDER_LOCATION};
    const camera_link::OlderCharacteristic clear[] = {camera_link::OLDER_PLAIN_DEVICE_ID,
                                                      camera_link::OLDER_PLAIN_DEVICE_NAME, camera_link::OLDER_TIME,
                                                      camera_link::OLDER_LOCATION};
    const size_t neededCount = inTheClear ? sizeof(clear) / sizeof(clear[0]) : sizeof(withKey) / sizeof(withKey[0]);
    for (size_t i = 0; i < neededCount; i++) {
        const camera_link::OlderCharacteristic which = inTheClear ? clear[i] : withKey[i];
        // The list shows what the camera has instead.
        if (!found(which) && endAfterListing(session_end::Reason::Failed, "%s: not on this camera",
                                             CHARACTERISTIC_NAMES[which]))
            return;
        if (!found(which)) {
            fail("%s: not on this camera", CHARACTERISTIC_NAMES[which]);
            return;
        }
    }
    if (!inTheClear) {
        startRead(camera_link::OLDER_KEY, Step::Key);
        return;
    }
    logStep("older: no identifier for the key - the identity in the clear");
    notifyIndex = 0;
    nextNotifyCharacteristic();
}

void onKey(const camera_link::Event &event)
{
    if (inTheClear) { // the key only serves the camera's text: going on without it
        if (event.status == BLE_GATT_STATUS_SUCCESS && event.read.length >= lumix::KEY_LENGTH)
            logStep("older: key read");
        else
            logStep("older: key not read (GATT 0x%04x, %u bytes) - going on", event.status, event.read.length);
        readCameraText();
        return;
    }
    if (event.status != BLE_GATT_STATUS_SUCCESS || event.read.length < lumix::KEY_LENGTH) {
        fail("key: not read (GATT 0x%04x, %u bytes)", event.status, event.read.length);
        return;
    }
    memcpy(key, event.read.data, lumix::KEY_LENGTH);
    logStep("older: key read");
    writeDeviceId();
}

// A refused write of the introduction or the time means the camera does not take the card.
bool writeAccepted(const camera_link::Event &event, camera_link::OlderCharacteristic which)
{
    if (event.status == BLE_GATT_STATUS_SUCCESS) {
        logStep("older: %s written", CHARACTERISTIC_NAMES[which]);
        return true;
    }
    if (!endAfterListing(session_end::Reason::Refused, "%s: refused (GATT 0x%04x)", CHARACTERISTIC_NAMES[which],
                         event.status))
        endWith(session_end::Reason::Refused, "%s: refused (GATT 0x%04x)", CHARACTERISTIC_NAMES[which], event.status);
    return false;
}

// The two values the older app reads (the camera's Wi-Fi network and password): the content is
// never logged. A refusal does not end the session.
void onCameraRead(const camera_link::Event &event, camera_link::OlderCharacteristic which)
{
    if (event.status == BLE_GATT_STATUS_SUCCESS)
        logStep("older: %s read (content not logged)", CHARACTERISTIC_NAMES[which]);
    else
        logStep("older: %s not read (GATT 0x%04x) - going on", CHARACTERISTIC_NAMES[which], event.status);
}

// A notification: its handle and up to 8 bytes. 01 on either notify characteristic means the
// camera knows the card.
void onNotified(const camera_link::Event &event)
{
    const char *name = "other";
    for (uint8_t i = 0; i < camera_link::OLDER_CHARACTERISTIC_COUNT; i++)
        if (handles[i] != 0 && handles[i] == event.read.handle)
            name = CHARACTERISTIC_NAMES[i];
    char bytes[3 * camera_link::MAX_READ_LENGTH + 1] = "";
    for (uint8_t i = 0; i < event.read.length; i++)
        snprintf(bytes + 3 * i, sizeof(bytes) - 3 * i, "%02x ", event.read.data[i]);
    logStep("older: notification 0x%04x (%s), %u bytes: %s", event.read.handle, name, event.read.length, bytes);
    if (event.read.length == 0)
        return;
    const uint8_t value = event.read.data[0];
    if (value == lumix::OLDER_KNOWN && event.read.handle == handles[camera_link::OLDER_LOCATION_NOTIFY])
        knownByLocationNotify = true;
    if (value == lumix::OLDER_KNOWN && event.read.handle == handles[camera_link::OLDER_TIME_NOTIFY])
        knownByTimeNotify = true;
    if (value == lumix::OLDER_SWITCHING_OFF && event.read.handle == handles[camera_link::OLDER_LOCATION_NOTIFY])
        logStep("older: the camera is switching off");
    if (step == Step::WaitKnown && (knownByLocationNotify || knownByTimeNotify))
        afterKnown();
}

void onConnected()
{
    logStep("older: connected");
    if (!camera_connection::requestMtu()) {
        fail("MTU: request refused");
        return;
    }
    enter(Step::Mtu, camera_link::MTU_TIMEOUT_MS);
}

void onMtu(const camera_link::Event &event)
{
    logStep("older: MTU %u - looking for the characteristics in all handles", camera_connection::mtu(event));
    if (!camera_link::findOlderCharacteristics(FIRST_HANDLE, LAST_HANDLE))
        fail("characteristics: request refused");
    else
        enter(Step::Characteristics, camera_link::REQUEST_TIMEOUT_MS);
}

// Events that may come in any step of a connection. Returns true if it handled the event.
bool handleCommonEvent(const camera_link::Event &event)
{
    if (camera_connection::securityRequest(event))
        return true;
    using camera_link::EventType;
    switch (event.type) {
    case EventType::Disconnected:
        endWith(camera_connection::disconnectedReason(event.status, step == Step::Connecting),
                "the camera disconnected (HCI 0x%02x)", event.status);
        return true;
    case EventType::GattTimeout:
        fail("no ATT answer for 30 s");
        return true;
    case EventType::Notified:
        onNotified(event);
        return true;
    default:
        return false;
    }
}

void handleEvent(const camera_link::Event &event)
{
    using camera_link::EventType;
    const bool listing = step == Step::ListAttributes || step == Step::ListDeclarations;
    if (listing && (event.type == EventType::Disconnected || event.type == EventType::GattTimeout)) {
        if (event.type == EventType::Disconnected)
            logStep("gatt: list cut short - the camera disconnected (HCI 0x%02x)", event.status);
        else
            logStep("gatt: list cut short - no ATT answer for 30 s");
        if (endAfterList[0] != '\0') { // why the attempt failed is still why the list ran
            endWith(endAfterListReason, "%s", endAfterList);
            return;
        }
        if (timeWritten) { // the camera knew the card and took the time
            accept();
            return;
        }
    }
    if (handleCommonEvent(event))
        return;
    switch (step) {
    case Step::Connecting:
        if (event.type == EventType::Connected)
            onConnected();
        break;
    case Step::Mtu:
        if (event.type == EventType::MtuExchanged)
            onMtu(event);
        break;
    case Step::Characteristics:
        if (event.type == EventType::CharacteristicsFound)
            onCharacteristics(event);
        break;
    case Step::Descriptors:
        if (event.type == EventType::DescriptorsFound)
            onDescriptors(event);
        break;
    case Step::Notifications:
        if (event.type == EventType::WriteDone)
            onNotificationsWritten(event);
        break;
    case Step::Key:
        if (event.type == EventType::ReadDone)
            onKey(event);
        break;
    case Step::DeviceId:
        if (event.type != EventType::WriteDone)
            break;
        if (inTheClear && writeAccepted(event, camera_link::OLDER_PLAIN_DEVICE_ID))
            writePlainDeviceName();
        else if (!inTheClear && writeAccepted(event, camera_link::OLDER_DEVICE_ID))
            writeDeviceName();
        break;
    case Step::DeviceName:
        if (event.type == EventType::WriteDone &&
            writeAccepted(event, inTheClear ? camera_link::OLDER_PLAIN_DEVICE_NAME : camera_link::OLDER_DEVICE_NAME))
            readCameraName();
        break;
    case Step::CameraName:
        if (event.type == EventType::ReadDone) {
            onCameraRead(event, camera_link::OLDER_CAMERA_NAME);
            if (inTheClear)
                readKeyInTheClear();
            else
                readCameraText();
        }
        break;
    case Step::CameraText:
        if (event.type == EventType::ReadDone) {
            onCameraRead(event, camera_link::OLDER_CAMERA_TEXT);
            waitForKnown();
        }
        break;
    case Step::Time:
        if (event.type == EventType::WriteDone && writeAccepted(event, camera_link::OLDER_TIME)) {
            // As newer_session: in a lasting connection the camera takes the zone from the packet before.
            if (keepOpen)
                writeTime(Step::TimeAgain);
            else
                afterTimeWritten();
        }
        break;
    case Step::TimeAgain:
        // newer_session lets a refusal of this write go (endTimeAgain()); here every refused write is a
        // refusal (session_end.h), and the link stops only after three in a row (link_policy).
        if (event.type == EventType::WriteDone && writeAccepted(event, camera_link::OLDER_TIME))
            accept();
        break;
    case Step::Idle:
    case Step::ListAttributes:
        if (event.type == EventType::AttributesFound)
            onAttributes(event);
        break;
    case Step::ListDeclarations:
        if (event.type == EventType::ReadDone)
            onDeclaration(event);
        break;
    case Step::WaitKnown:
    case Step::Done:
        break;
    }
}

void handleTimeout()
{
    if (step == Step::ListAttributes || step == Step::ListDeclarations) {
        char why[32];
        snprintf(why, sizeof(why), "no answer in %lu s", (unsigned long)camera_connection::limitSeconds());
        endList(why);
        return;
    }
    if (step == Step::WaitKnown) { // a camera may be slow; the link counts it (link_policy)
        endWith(session_end::Reason::NotTaken, "no 01 from the camera in %lu s",
                (unsigned long)camera_connection::limitSeconds());
        return;
    }
    endWith(step == Step::Connecting ? session_end::Reason::NoAnswer : session_end::Reason::Failed,
            "no answer in step '%s' in %lu s", stepName(step), (unsigned long)camera_connection::limitSeconds());
}

} // namespace

namespace older_session {

bool start(const camera_list::Report &camera, const uint8_t uuid[lumix::UUID_LENGTH], bool keepConnection)
{
    if (!camera_connection::start(camera))
        return false;
    step = Step::Connecting; // camera_connection::start() began its time limit
    memcpy(cardUuid, uuid, sizeof(cardUuid));
    keepOpen = keepConnection;
    timeFromFixLogged = false;
    knownByLocationNotify = false;
    knownByTimeNotify = false;
    memset(handles, 0, sizeof(handles));
    memset(properties, 0, sizeof(properties));
    inTheClear = false;
    notifyIndex = 0;
    listPaused = false;
    listResumeFrom = 0;
    timeWritten = false;
    endAfterList[0] = '\0';
    return true;
}

bool poll()
{
    if (step == Step::Idle)
        return false;
    // A connection gone without its Disconnected event (camera_link's queue was full): read before the
    // events, so that a Disconnected queued meanwhile is handled as usual. While waiting for the
    // Wi-Fi step only the 300 s limit would end the session.
    const bool gone = step != Step::Connecting && !camera_link::connected();
    camera_link::Event event;
    while (step != Step::Idle && step != Step::Done && camera_link::nextEvent(&event))
        handleEvent(event);
    // Done: the connection is the caller's. newer_session closes it and waits for its Disconnected, so that
    // 'pair' can switch to the older dialect at once; nothing follows an older session: the link keeps the
    // connection, and pairing closes it right after saving the pairing (pairing.cpp finish()).
    if (step == Step::Done) {
        if (keepOpen) { // its events are the link's too
            step = Step::Idle;
            camera_connection::release();
        }
        return false; // pairing: ended (Accepted) at every poll until the caller cancels
    }
    if (step == Step::Idle)
        return false;
    if (gone) {
        fail("%s", camera_link::LOST_WITHOUT_EVENT);
        return false;
    }
    if (camera_connection::overLimit()) {
        handleTimeout(); // ends the session
        return false;
    }
    return true;
}

uint16_t locationHandle()
{
    return handles[camera_link::OLDER_LOCATION];
}

uint16_t locationNotifyHandle()
{
    return handles[camera_link::OLDER_LOCATION_NOTIFY];
}

void beginPairing()
{
    listArmed = true;
}

void cancel()
{
    if (step == Step::Idle)
        return;
    camera_connection::cancel();
    step = Step::Idle;
}

void logState()
{
    logger::transient("older: %s", step == Step::Idle ? "idle" : stepName(step));
}

} // namespace older_session
