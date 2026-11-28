#include "shutter.h"

#include <Arduino.h>
#include <ble_gatt.h>

#include "log.h"
#include "lumix.h"

namespace {

using shutter::Outcome;
using shutter::Status;

// The camera answered the two enter commands after 56 and 89 ms in the recording (docs/PROTOCOL.md).
constexpr uint32_t ANSWER_TIMEOUT_MS = 2000;
// How long the card holds the shutter down: the older app did at least 84 ms, and 1.8 s at most (a photo
// with the camera's autofocus).
constexpr uint32_t DOWN_MS = 100;

// Whether this camera has the remote control, in this connection.
enum class Found : uint8_t { Unknown, No, Yes };

// The steps of a photo, in order after finding the remote control; Leave after the last one.
enum class Step : uint8_t { Idle, Service, Characteristics, Descriptors, EnableAnswers, EnterFirst, EnterSecond,
                            Down, Held, Up, Leave };

Found found = Found::Unknown;
uint16_t commandHandle = 0;
uint8_t commandProperties = 0; // camera_link::PROPERTY_*
uint16_t answerHandle = 0;
uint8_t answerProperties = 0;
uint16_t serviceEnd = 0;

Step step = Step::Idle;
uint32_t stepStart = 0;
bool wanted = false;   // a photo is wanted or under way, until its outcome is known
bool entered = false;  // the camera took the first enter: leave it again
bool writing = false;  // a write of ours is under way; its WriteDone has not come
bool answered = false; // the answer to an enter has come
uint8_t answer = 0;
Outcome outcome = Outcome::None;

uint8_t txData[2]; // the write in progress; the SoftDevice may read it until WriteDone
static_assert(sizeof(camera_link::CCCD_NOTIFICATIONS) == sizeof(txData), "the CCCD value fits");

void enter(Step next)
{
    step = next;
    stepStart = millis();
    writing = false;
    answered = false;
}

void finishWith(Outcome result)
{
    wanted = false;
    outcome = result;
}

// Tells the camera to leave the remote control, if it took the first enter. Whether it goes through does not
// change the outcome.
void leave()
{
    if (!entered) {
        enter(Step::Idle);
        return;
    }
    entered = false;
    txData[0] = lumix::SHUTTER_LEAVE;
    enter(Step::Leave);
    if (!camera_link::write(commandHandle, txData, 1, (commandProperties & camera_link::PROPERTY_WRITE) != 0))
        enter(Step::Idle);
    else
        writing = true;
}

// The photo ends with Refused.
void fail(const char *why)
{
    logger::line("shutter: refused - %s", why);
    finishWith(Outcome::Refused);
    leave();
}

// Writes one command and moves to the step that waits for it.
void sendCommand(uint8_t command, Step next)
{
    txData[0] = command;
    enter(next);
    if (!camera_link::write(commandHandle, txData, 1, (commandProperties & camera_link::PROPERTY_WRITE) != 0)) {
        fail("the SoftDevice refused the write");
        return;
    }
    writing = true;
}

void notOnThisCamera(const char *why)
{
    found = Found::No;
    logger::transient("shutter: no remote control on this camera - %s", why);
    enter(Step::Idle);
}

void ready()
{
    found = Found::Yes;
    logger::transient("shutter: remote control ready");
    enter(Step::Idle);
}

void findService()
{
    enter(Step::Service);
    if (!camera_link::findShutterService())
        notOnThisCamera("search refused by the SoftDevice");
}

void enableAnswers(uint16_t cccdHandle)
{
    const uint8_t *value = (answerProperties & camera_link::PROPERTY_NOTIFY) != 0 ? camera_link::CCCD_NOTIFICATIONS
                                                                                 : camera_link::CCCD_INDICATIONS;
    txData[0] = value[0];
    txData[1] = value[1];
    enter(Step::EnableAnswers);
    if (!camera_link::write(cccdHandle, txData, sizeof(txData)))
        ready(); // the camera may answer without it, as the S5II does (docs/PROTOCOL.md)
    else
        writing = true;
}

void searchDescriptors(uint16_t from)
{
    enter(Step::Descriptors);
    if (!camera_link::findDescriptors(from, serviceEnd))
        ready(); // as enableAnswers()
}

void onServiceFound(const camera_link::Event &event)
{
    if (!event.service.found) {
        notOnThisCamera(event.status == BLE_GATT_STATUS_SUCCESS ? "no such service"
                        : event.status == BLE_GATT_STATUS_ATTERR_ATTRIBUTE_NOT_FOUND ? "no such service"
                                                                                     : "the service search failed");
        return;
    }
    commandHandle = answerHandle = 0;
    serviceEnd = event.service.endHandle;
    enter(Step::Characteristics);
    if (!camera_link::findShutterCharacteristics(event.service.startHandle, serviceEnd))
        notOnThisCamera("characteristic search refused by the SoftDevice");
}

void onCharacteristicsFound(const camera_link::Event &event)
{
    for (uint8_t i = 0; i < event.characteristics.shutterCount; i++) {
        const camera_link::FoundShutterCharacteristic &entry = event.characteristics.shutterList[i];
        if (entry.which == camera_link::SHUTTER_COMMAND) {
            commandHandle = entry.valueHandle;
            commandProperties = entry.properties;
        } else {
            answerHandle = entry.valueHandle;
            answerProperties = entry.properties;
        }
    }
    const uint16_t last = event.characteristics.lastHandle;
    if (event.status == BLE_GATT_STATUS_SUCCESS && last != 0 && last < serviceEnd) {
        if (!camera_link::findShutterCharacteristics(last + 1, serviceEnd))
            notOnThisCamera("characteristic search refused by the SoftDevice");
        return;
    }
    const uint8_t writable = camera_link::PROPERTY_WRITE | camera_link::PROPERTY_WRITE_NO_RESPONSE;
    const uint8_t notifying = camera_link::PROPERTY_NOTIFY | camera_link::PROPERTY_INDICATE;
    if (commandHandle == 0 || (commandProperties & writable) == 0 || answerHandle == 0 ||
        (answerProperties & notifying) == 0)
        notOnThisCamera("its characteristics are not there or not as expected");
    else if (answerHandle < serviceEnd)
        searchDescriptors(answerHandle + 1);
    else
        ready();
}

void onDescriptorsFound(const camera_link::Event &event)
{
    const uint16_t last = event.descriptors.lastHandle;
    if (event.descriptors.cccdHandle != 0)
        enableAnswers(event.descriptors.cccdHandle);
    else if (event.status == BLE_GATT_STATUS_SUCCESS && !event.descriptors.nextCharacteristic && last != 0 &&
             last < serviceEnd)
        searchDescriptors(last + 1);
    else
        ready();
}

// Whether the enter command has both its answers: the write response and the notification.
bool enterDone()
{
    return !writing && answered;
}

// Moves on once an enter is answered; the answer 00 goes on, another one ends the photo.
void afterEnter(Step next)
{
    if (!enterDone())
        return;
    if (answer != lumix::SHUTTER_ANSWER_OK) {
        char why[48];
        snprintf(why, sizeof(why), "the camera answered 0x%02x", answer);
        fail(why);
        return;
    }
    if (next == Step::EnterSecond)
        sendCommand(lumix::SHUTTER_ENTER_SECOND, next);
    else
        sendCommand(lumix::SHUTTER_DOWN, next);
}

void onWritten(uint16_t status)
{
    switch (step) {
    case Step::EnableAnswers:
        if (status != BLE_GATT_STATUS_SUCCESS)
            logger::transient("shutter: answers not enabled (GATT 0x%04x) - going on", status);
        ready();
        return;
    case Step::EnterFirst:
        if (status != BLE_GATT_STATUS_SUCCESS)
            break;
        entered = true; // the camera took it: leave it at the end of the photo
        afterEnter(Step::EnterSecond);
        return;
    case Step::EnterSecond:
        if (status != BLE_GATT_STATUS_SUCCESS)
            break;
        afterEnter(Step::Down);
        return;
    case Step::Down:
        if (status != BLE_GATT_STATUS_SUCCESS)
            break;
        enter(Step::Held);
        return;
    case Step::Up:
        if (status != BLE_GATT_STATUS_SUCCESS)
            break;
        logger::line("shutter: the camera took it");
        finishWith(Outcome::Taken);
        leave();
        return;
    case Step::Leave:
        if (status != BLE_GATT_STATUS_SUCCESS)
            logger::transient("shutter: leaving refused (GATT 0x%04x)", status);
        enter(Step::Idle);
        return;
    default:
        return;
    }
    char why[48];
    snprintf(why, sizeof(why), "refused (GATT 0x%04x)", status);
    fail(why);
}

// The steps that wait for the camera's answer to a request: its limit, and whether the wait is over.
bool overdue(uint32_t now)
{
    return now - stepStart >= camera_link::REQUEST_TIMEOUT_MS;
}

} // namespace

namespace shutter {

void connectionStarted()
{
    found = Found::Unknown;
    commandHandle = answerHandle = serviceEnd = 0;
    commandProperties = answerProperties = 0;
    step = Step::Idle;
    writing = answered = entered = false;
    wanted = false;
}

void connectionEnded()
{
    if (wanted) {
        logger::line("shutter: refused - the connection ended");
        outcome = Outcome::Refused;
    }
    connectionStarted();
}

void request()
{
    wanted = true; // one that runs already is the same photo
}

void refuse(const char *why)
{
    logger::line("shutter: refused - %s", why);
    outcome = Outcome::Refused;
}

Status poll(uint32_t now, bool prepare)
{
    if (step == Step::Idle && wanted && found == Found::No) {
        fail("no remote control on this camera");
        return Status::Free;
    }
    if (step == Step::Idle && wanted && found == Found::Yes)
        sendCommand(lumix::SHUTTER_ENTER_FIRST, Step::EnterFirst);
    else if (step == Step::Idle && found == Found::Unknown && (wanted || prepare))
        findService();
    else if (step == Step::EnterFirst || step == Step::EnterSecond) {
        if (!writing && answered) { // both came while the link read the events
            afterEnter(step == Step::EnterFirst ? Step::EnterSecond : Step::Down);
        } else if (!writing && now - stepStart >= ANSWER_TIMEOUT_MS) {
            fail("the camera does not answer");
        }
    } else if (step == Step::Held && now - stepStart >= DOWN_MS) {
        sendCommand(lumix::SHUTTER_UP, Step::Up);
    }
    if (step == Step::Idle)
        return Status::Free;
    if (writing && overdue(now))
        return Status::NoAnswer;
    if ((step == Step::Service || step == Step::Characteristics || step == Step::Descriptors) && overdue(now))
        return Status::NoAnswer;
    return Status::Busy;
}

bool handle(const camera_link::Event &event)
{
    using camera_link::EventType;
    switch (event.type) {
    case EventType::ServiceFound:
        if (step != Step::Service)
            return false;
        onServiceFound(event);
        return true;
    case EventType::CharacteristicsFound:
        if (step != Step::Characteristics)
            return false;
        onCharacteristicsFound(event);
        return true;
    case EventType::DescriptorsFound:
        if (step != Step::Descriptors)
            return false;
        onDescriptorsFound(event);
        return true;
    case EventType::WriteDone:
        if (!writing)
            return false;
        writing = false;
        onWritten(event.status);
        return true;
    case EventType::Notified:
        if (answerHandle == 0 || event.read.handle != answerHandle)
            return false;
        answered = true;
        answer = event.read.length > 0 ? event.read.data[0] : 0xFF;
        if (step == Step::EnterFirst && !writing)
            afterEnter(Step::EnterSecond);
        else if (step == Step::EnterSecond && !writing)
            afterEnter(Step::Down);
        return true;
    default:
        return false;
    }
}

Outcome takeOutcome()
{
    const Outcome result = outcome;
    outcome = Outcome::None;
    return result;
}

} // namespace shutter
