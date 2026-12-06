#include "newer_session.h"

#include <ble_gatt.h>
#include <stdio.h>
#include <string.h>

#include "camera_connection.h"
#include "camera_link.h"
#include "handle_cache.h"
#include "link_policy.h"
#include "log.h"
#include "tz_store.h"
#include "version.h"

namespace {

using camera_link::NewerCharacteristic;
using camera_connection::setFailure;

// The other time limits are camera_link's (CONNECT_TIMEOUT_MS, MTU_TIMEOUT_MS, REQUEST_TIMEOUT_MS).
constexpr uint32_t DISCONNECT_MS = 5000;

// A write request carries 3 bytes of ATT header; the longest write is the 32-byte app name.
constexpr uint16_t ATT_WRITE_HEADER = 3;
constexpr uint16_t MTU_NEEDED = lumix::APP_NAME_LENGTH + ATT_WRITE_HEADER;

// Names shown by the camera.
constexpr const char *APP_NAME = "gpxcam T1000-E " FW_VERSION;

enum class Step { Idle, Connecting, Mtu, Service, Characteristics, Key, DeviceId, AppName, DeviceName, Time,
                  TimeAgain, Disconnecting, Done };

Step step = Step::Idle; // the time limit of each step: camera_connection
bool keepOpen = false;
bool writingTime = true; // this introduction writes the time: not with the clock off in a lasting connection

uint8_t cardUuid[lumix::UUID_LENGTH];
newer_session::Discovered info = {}; // MTU, service end, handles and properties

// The handles kept from the last introduction (handle_cache, newer_session::forgetHandles()).
static_assert(handle_cache::CHARACTERISTIC_COUNT == camera_link::NEWER_CHARACTERISTIC_COUNT, "same characteristics");
uint8_t sessionSerial[lumix::SERIAL_LENGTH]; // the camera of this session
handle_cache::Handles keptHandles = {};       // valid when usingKept
bool usingKept = false;                       // this session skips the discovery
uint8_t key[lumix::KEY_LENGTH];

// The data of the write in progress; the SoftDevice may read it until WriteDone.
uint8_t txData[lumix::APP_NAME_LENGTH];
static_assert(lumix::DEVICE_ID_LENGTH <= sizeof(txData) && lumix::DEVICE_NAME_MAX_LENGTH <= sizeof(txData) &&
                  lumix::TIME_LENGTH <= sizeof(txData),
              "every write fits txData");

const char *stepName(Step s)
{
    switch (s) {
    case Step::Connecting:
        return "connect";
    case Step::Mtu:
        return "MTU";
    case Step::Service:
        return "service";
    case Step::Characteristics:
        return "characteristics";
    case Step::Key:
        return "key";
    case Step::DeviceId:
        return "identifier";
    case Step::AppName:
        return "app name";
    case Step::DeviceName:
        return "device name";
    case Step::Time:
        return "time";
    case Step::TimeAgain:
        return "time again";
    case Step::Disconnecting:
        return "disconnect";
    case Step::Idle:
    case Step::Done:
        break;
    }
    return "-";
}

void enter(Step next, uint32_t limitMs)
{
    step = next;
    camera_connection::enter(limitMs);
}

// Closes the connection (also after success) and waits for the Disconnected event.
void closeLink()
{
    if (camera_link::close())
        enter(Step::Disconnecting, DISCONNECT_MS);
    else
        step = Step::Done;
}

// After a full discovery the camera accepted: the handles serve the next session.
void keepHandles()
{
    handle_cache::Handles handles = {};
    handles.serviceEnd = info.serviceEnd;
    memcpy(handles.valueHandle, info.valueHandle, sizeof(handles.valueHandle));
    memcpy(handles.properties, info.properties, sizeof(handles.properties));
    handle_cache::keep(sessionSerial, handles);
    logger::transient("camera: handles kept for the next connection");
}

// An error once connected may come from a wrong handle: the kept ones are forgotten. Without a connection (no
// answer, or HCI 0x3e: not established) no handle was used, so they stay.
void fail(session_end::Reason reason = session_end::Reason::Failed)
{
    if (step != Step::Connecting)
        newer_session::forgetHandles(camera_connection::failure());
    camera_connection::setEndReason(reason);
    closeLink();
}

void requestCharacteristics(uint16_t fromHandle)
{
    if (!camera_link::findNewerCharacteristics(fromHandle, info.serviceEnd)) {
        setFailure("characteristics: request refused");
        fail();
    }
}

// Starts a write of txData[0..length) to the characteristic and moves to the next step.
void startWrite(NewerCharacteristic which, size_t length, Step next)
{
    if (length + ATT_WRITE_HEADER > info.mtu) {
        setFailure("%s: %u bytes do not fit MTU %u", stepName(next), (unsigned)length, info.mtu);
        fail();
    } else if (!camera_link::write(info.valueHandle[which], txData, (uint16_t)length)) {
        setFailure("%s: write refused by the SoftDevice", stepName(next));
        fail();
    } else {
        enter(next, camera_link::REQUEST_TIMEOUT_MS);
    }
}

void writeDeviceId()
{
    lumix::deviceIdPlain(cardUuid, txData);
    lumix::applyKey(txData, lumix::DEVICE_ID_LENGTH, key);
    startWrite(camera_link::DEVICE_ID, lumix::DEVICE_ID_LENGTH, Step::DeviceId);
}

void writeAppName()
{
    lumix::appName(APP_NAME, txData);
    startWrite(camera_link::APP_NAME, lumix::APP_NAME_LENGTH, Step::AppName);
}

void writeDeviceName()
{
    const size_t length = lumix::deviceNamePlain(camera_connection::DEVICE_NAME, txData);
    lumix::applyKey(txData, length, key);
    startWrite(camera_link::DEVICE_NAME, length, Step::DeviceName);
}

// The time of this moment into txData (camera_connection::timePacket()), with a line when it comes from the
// last fix. False without a GPS time.
bool makeTimePacket(camera_connection::TimeSource *source)
{
    if (!camera_connection::timePacket(txData, source))
        return false;
    if (source->fromLastFix)
        logger::line("camera: no fresh GPS time - the time of the fix %lu s ago",
                     (unsigned long)(source->fixAgeMs / 1000));
    return true;
}

void writeTime()
{
    camera_connection::TimeSource source;
    if (!makeTimePacket(&source)) {
        setFailure("time: no GPS time any more");
        fail();
        return;
    }
    logger::transient("camera: time zone %d min%s", source.zone.standardOffsetMinutes,
                      source.zone.summerTime ? " + summer time" : "");
    startWrite(camera_link::TIME, lumix::TIME_LENGTH, Step::Time);
}

// With the clock off ('clock off', tz_store) a connection that stays open writes no time: the
// camera keeps its own clock and time zone and still takes the card and its locations (tested
// on the S5II, docs/PROTOCOL.md). Pairing always writes the time.
void introduceWithoutTime()
{
    logger::transient("camera: clock off - no time written");
    camera_connection::setEndReason(session_end::Reason::Accepted);
    if (!usingKept)
        keepHandles();
    step = Step::Done; // the link goes on with the open connection
}

// The second time write only makes the zone of the first count (onTimeAccepted()): when it
// cannot be sent or is refused, the link goes on and the zone counts from the next connection.
void endTimeAgain(const char *what)
{
    logger::line("camera: time again %s - the time zone counts from the next connection", what);
    step = Step::Done; // the link goes on with the open connection
}

// No answer in time still ends the session (handleTimeout()): the write stays pending in the
// SoftDevice, which then refuses the link's next write.
void writeTimeAgain()
{
    camera_connection::TimeSource source;
    if (!makeTimePacket(&source))
        endTimeAgain("not sent: no GPS time any more");
    else if (!camera_link::write(info.valueHandle[camera_link::TIME], txData, lumix::TIME_LENGTH))
        endTimeAgain("not sent: write refused by the SoftDevice");
    else
        enter(Step::TimeAgain, camera_link::REQUEST_TIMEOUT_MS);
}

void readKey()
{
    for (uint8_t which = 0; which < camera_link::INTRODUCTION_CHARACTERISTICS; which++) {
        if (info.valueHandle[which] == 0) {
            setFailure("characteristics: number %u (0 = key .. 4 = time) not found", (unsigned)which);
            fail();
            return;
        }
        const uint8_t needed = which == camera_link::KEY ? camera_link::PROPERTY_READ : camera_link::PROPERTY_WRITE;
        if ((info.properties[which] & needed) == 0) {
            setFailure("characteristics: no %s on characteristic %u", needed == camera_link::PROPERTY_READ ? "read" : "write",
                       (unsigned)which);
            fail();
            return;
        }
    }
    unsigned count = 0;
    for (uint16_t handle : info.valueHandle)
        count += handle != 0;
    logger::transient(usingKept ? "camera: %u of %u characteristics from the last connection"
                                : "camera: service and %u of %u characteristics found",
                      count, (unsigned)camera_link::NEWER_CHARACTERISTIC_COUNT);
    if (!camera_link::read(info.valueHandle[camera_link::KEY])) {
        setFailure("key: read refused by the SoftDevice");
        fail();
        return;
    }
    enter(Step::Key, camera_link::REQUEST_TIMEOUT_MS);
}

void onCharacteristics(const camera_link::Event &event)
{
    for (uint8_t i = 0; i < event.characteristics.count; i++) {
        const camera_link::FoundNewerCharacteristic &entry = event.characteristics.list[i];
        info.valueHandle[entry.which] = entry.valueHandle;
        info.properties[entry.which] = entry.properties;
    }
    const uint16_t next = camera_link::nextCharacteristicsFrom(event, info.serviceEnd);
    if (next == 0) {
        readKey();
        return;
    }
    enter(Step::Characteristics, camera_link::REQUEST_TIMEOUT_MS);
    requestCharacteristics(next);
}

link_policy::IntroductionWrite introductionWrite(Step s)
{
    switch (s) {
    case Step::DeviceId:
        return link_policy::IntroductionWrite::Identifier;
    case Step::AppName:
        return link_policy::IntroductionWrite::AppName;
    case Step::DeviceName:
        return link_policy::IntroductionWrite::DeviceName;
    default:
        return link_policy::IntroductionWrite::Time;
    }
}

// A write answer: next step on success, failure otherwise.
void onWritten(const camera_link::Event &event, void (*next)())
{
    if (event.status != BLE_GATT_STATUS_SUCCESS) {
        setFailure("%s: refused (GATT 0x%04x)", stepName(step), event.status);
        const bool unknownCard = link_policy::refusalMeansUnknownCard(introductionWrite(step), writingTime);
        fail(unknownCard ? session_end::Reason::Refused : session_end::Reason::Failed);
        return;
    }
    logger::transient("camera: %s accepted", stepName(step));
    next();
}

// The camera knows the card. A connection that stays open writes the time once more: the
// camera takes the time zone offset from the time packet before the last one (only the
// summer-time flag from the last), so the second packet makes the zone of the first count
// (tested on the S5II, docs/PROTOCOL.md). Pairing writes it once; the connection after it
// writes it twice.
void onTimeAccepted()
{
    camera_connection::setEndReason(session_end::Reason::Accepted);
    if (!usingKept)
        keepHandles();
    if (keepOpen)
        writeTimeAgain();
    else
        closeLink();
}

void onTimeAgainWritten(const camera_link::Event &event)
{
    if (event.status != BLE_GATT_STATUS_SUCCESS) {
        char what[32];
        snprintf(what, sizeof(what), "refused (GATT 0x%04x)", event.status);
        endTimeAgain(what);
        return;
    }
    logger::transient("camera: time again accepted");
    step = Step::Done; // the link goes on with the open connection
}

void onMtu(const camera_link::Event &event)
{
    info.mtu = camera_connection::mtu(event);
    logger::transient("camera: MTU %u", info.mtu);
    if (info.mtu < MTU_NEEDED) {
        setFailure("MTU: %u, writes of 32 bytes need %u", info.mtu, MTU_NEEDED);
        fail();
    } else if (usingKept) {
        info.serviceEnd = keptHandles.serviceEnd;
        memcpy(info.valueHandle, keptHandles.valueHandle, sizeof(info.valueHandle));
        memcpy(info.properties, keptHandles.properties, sizeof(info.properties));
        readKey();
    } else if (!camera_link::findService()) {
        setFailure("service: request refused");
        fail();
    } else {
        enter(Step::Service, camera_link::REQUEST_TIMEOUT_MS);
    }
}

void onService(const camera_link::Event &event)
{
    if (!event.service.found) {
        // The camera says it has no such service: "attribute not found", or an answer without one. 'pair'
        // switches to the older dialect then (pairing.cpp); any other error is only a failed attempt.
        if (event.status == BLE_GATT_STATUS_ATTERR_ATTRIBUTE_NOT_FOUND || event.status == BLE_GATT_STATUS_SUCCESS) {
            setFailure("service: the newer dialect is not on this camera (GATT 0x%04x)", event.status);
            fail(session_end::Reason::NoNewerService);
        } else {
            setFailure("service: not found (GATT 0x%04x)", event.status);
            fail();
        }
        return;
    }
    info.serviceEnd = event.service.endHandle;
    enter(Step::Characteristics, camera_link::REQUEST_TIMEOUT_MS);
    requestCharacteristics(event.service.startHandle);
}

void onKey(const camera_link::Event &event)
{
    if (event.status != BLE_GATT_STATUS_SUCCESS || event.read.length < lumix::KEY_LENGTH) {
        setFailure("key: not read (GATT 0x%04x, %u bytes)", event.status, event.read.length);
        fail();
        return;
    }
    memcpy(key, event.read.data, lumix::KEY_LENGTH);
    logger::transient("camera: key read");
    writeDeviceId();
}

void onConnected()
{
    logger::transient("camera: connected");
    if (!camera_connection::requestMtu()) {
        setFailure("MTU: request refused");
        fail();
        return;
    }
    enter(Step::Mtu, camera_link::MTU_TIMEOUT_MS);
}

// Events that may come in any step.
bool handleCommonEvent(const camera_link::Event &event)
{
    if (camera_connection::securityRequest(event))
        return true;
    switch (event.type) {
    case camera_link::EventType::Disconnected:
        if (step != Step::Disconnecting) {
            setFailure("%s: the camera disconnected (HCI 0x%02x)", stepName(step), event.status);
            session_end::Reason reason = camera_connection::disconnectedReason(event.status, step == Step::Connecting);
            // It took the time: an end at the second write says nothing about the card.
            if (reason == session_end::Reason::NotTaken &&
                camera_connection::endReason() == session_end::Reason::Accepted)
                reason = session_end::Reason::EndedEarly;
            if (camera_connection::endReason() != session_end::Reason::Accepted &&
                reason != session_end::Reason::NotEstablished) // as in fail()
                newer_session::forgetHandles(camera_connection::failure());
            camera_connection::setEndReason(reason); // the link is gone, also after an accepted time
        }
        step = Step::Done;
        return true;
    case camera_link::EventType::GattTimeout:
        setFailure("%s: no ATT answer for 30 s", stepName(step));
        fail();
        return true;
    default:
        return false;
    }
}

void handleEvent(const camera_link::Event &event)
{
    if (handleCommonEvent(event))
        return;
    using camera_link::EventType;
    switch (step) {
    case Step::Connecting:
        if (event.type == EventType::Connected)
            onConnected();
        break;
    case Step::Mtu:
        if (event.type == EventType::MtuExchanged)
            onMtu(event);
        break;
    case Step::Service:
        if (event.type == EventType::ServiceFound)
            onService(event);
        break;
    case Step::Characteristics:
        if (event.type == EventType::CharacteristicsFound)
            onCharacteristics(event);
        break;
    case Step::Key:
        if (event.type == EventType::ReadDone)
            onKey(event);
        break;
    case Step::DeviceId:
        if (event.type == EventType::WriteDone)
            onWritten(event, writeAppName);
        break;
    case Step::AppName:
        if (event.type == EventType::WriteDone)
            onWritten(event, writeDeviceName);
        break;
    case Step::DeviceName:
        if (event.type == EventType::WriteDone)
            onWritten(event, writingTime ? writeTime : introduceWithoutTime);
        break;
    case Step::Time:
        if (event.type == EventType::WriteDone)
            onWritten(event, onTimeAccepted);
        break;
    case Step::TimeAgain:
        if (event.type == EventType::WriteDone)
            onTimeAgainWritten(event);
        break;
    case Step::Disconnecting:
    case Step::Idle:
    case Step::Done:
        break;
    }
}

void handleTimeout()
{
    switch (step) {
    case Step::Disconnecting:
        // The SoftDevice ends the link itself by supervision timeout; the next start
        // closes a link that is still open.
        step = Step::Done;
        break;
    case Step::Connecting:
        setFailure("connect: no answer in %lu s", (unsigned long)camera_connection::limitSeconds());
        fail(session_end::Reason::NoAnswer); // closes a connection that came up just now
        break;
    default:
        setFailure("%s: no answer in %lu s", stepName(step), (unsigned long)camera_connection::limitSeconds());
        fail();
        break;
    }
}

} // namespace

namespace newer_session {

bool start(const camera_list::Report &camera, const uint8_t uuid[lumix::UUID_LENGTH], bool keepConnection)
{
    if (!camera_connection::start(camera))
        return false;
    step = Step::Connecting; // camera_connection::start() began its time limit
    memcpy(cardUuid, uuid, sizeof(cardUuid));
    memcpy(sessionSerial, camera.camera.serial, sizeof(sessionSerial));
    const handle_cache::Lookup lookup = handle_cache::find(sessionSerial, &keptHandles);
    if (lookup == handle_cache::Lookup::OtherCameraForgotten)
        logger::transient("camera: handles forgotten - another camera");
    usingKept = lookup == handle_cache::Lookup::Found;
    info = {};
    info.mtu = BLE_GATT_ATT_MTU_DEFAULT;
    keepOpen = keepConnection;
    writingTime = !keepConnection || tz_store::setsClock();
    return true;
}

bool poll()
{
    if (step == Step::Idle)
        return false;
    camera_link::Event event;
    while (step != Step::Done && camera_link::nextEvent(&event))
        handleEvent(event);
    if (step != Step::Done && camera_connection::overLimit())
        handleTimeout();
    if (step != Step::Done)
        return true;
    step = Step::Idle;
    camera_connection::release();
    return false;
}

bool writesTime()
{
    return writingTime;
}

const Discovered &discovered()
{
    return info;
}

void forgetHandles(const char *why)
{
    if (handle_cache::forget())
        logger::transient("camera: handles forgotten - %s", why);
}

void cancel()
{
    if (step == Step::Idle)
        return;
    camera_connection::cancel();
    step = Step::Idle;
}

} // namespace newer_session
