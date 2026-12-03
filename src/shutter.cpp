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
// How long the card holds the shutter down: 0.76 to 0.86 s for most photos of the recording (docs/PROTOCOL.md).
constexpr uint32_t DOWN_MS = 800;
// How long it stays entered after the up, so that the camera has taken its photo when it is left.
constexpr uint32_t LEAVE_AFTER_MS = 2000;

// Whether this camera has the shutter, in this connection.
enum class Found : uint8_t { Unknown, No, Yes };

// The steps of a photo, in order after finding the service. Held and Settling wait, with no request under way.
enum class Step : uint8_t { Idle, Service, Characteristics, Descriptors, EnableAnswers, EnterFirst, EnterSecond,
                            Down, Held, Up, Settling, Leave };

camera_link::ShutterPlace place = camera_link::ShutterPlace::Newer; // of the connection
Found found = Found::Unknown;
uint16_t commandHandle = 0; // writable with response
uint16_t answerHandle = 0;  // notifies
uint16_t serviceEnd = 0;

Step step = Step::Idle;
uint32_t stepStart = 0;
bool wanted = false;   // a photo is wanted or under way, until its outcome is known
bool again = false;    // and one more after it, clicked before its press
bool entered = false;  // the camera accepted the first enter: leave it again
bool writing = false;  // a write of ours is under way; its WriteDone has not come
bool answered = false; // the answer to an enter has come
uint8_t answer = 0;
Outcome outcome = Outcome::None;

// When each command of the photo was sent and what it took, for the line the log does not keep.
struct CommandTimes {
    uint8_t command;
    uint32_t sentMs;
    uint32_t tookMs; // 0: no answer (yet)
};
constexpr uint8_t MAX_COMMANDS = 5; // 01, 02, 04, 05, 03
CommandTimes times[MAX_COMMANDS];
uint8_t timesCount = 0;

uint8_t txData[2]; // the write in progress; the SoftDevice may read it until WriteDone
static_assert(sizeof(camera_link::CCCD_NOTIFICATIONS) == sizeof(txData), "the CCCD value fits");

void enter(Step next)
{
    step = next;
    stepStart = millis();
    answered = false;
}

void finishWith(Outcome result)
{
    wanted = result == Outcome::Accepted && again; // the one that waits, if the camera accepted this one
    again = false;
    outcome = result;
}

// Writes one command and moves to the step that waits for it; false when the SoftDevice does not make it.
bool writeCommand(uint8_t command, Step next)
{
    txData[0] = command;
    enter(next);
    writing = camera_link::write(commandHandle, txData, 1);
    if (writing && timesCount < MAX_COMMANDS)
        times[timesCount++] = {command, millis(), 0};
    return writing;
}

// The command under way is answered: its write, or for an enter also the camera's answer.
void noteAnswered()
{
    if (timesCount > 0)
        times[timesCount - 1].tookMs = millis() - times[timesCount - 1].sentMs;
}

// What each command took, from the first one: "01 +0 ms (56), 02 +58 ms (89), ...", in a line the log does not keep.
void logTimes()
{
    if (timesCount == 0)
        return;
    char text[logger::TEXT_MAX] = "shutter:";
    for (uint8_t i = 0; i < timesCount; i++) {
        const size_t used = strlen(text);
        snprintf(&text[used], sizeof(text) - used, "%s %02x +%lu ms (%lu)", i > 0 ? "," : "", times[i].command,
                 (unsigned long)(times[i].sentMs - times[0].sentMs), (unsigned long)times[i].tookMs);
    }
    logger::transient("%s", text);
    timesCount = 0;
}

// Tells the camera to leave, if it accepted the first enter. Whether it goes through does not change the outcome.
void leave()
{
    const bool tell = entered;
    entered = false;
    if (!tell || !writeCommand(lumix::SHUTTER_LEAVE, Step::Leave)) {
        enter(Step::Idle);
        logTimes();
    }
}

// The photo ends with Refused.
void fail(const char *why)
{
    logger::line("shutter: refused - %s", why);
    finishWith(Outcome::Refused);
    leave();
}

// The same, and which command: what happened, then the step.
void failAtStep(const char *what)
{
    char why[56];
    snprintf(why, sizeof(why), "%s %s", what, shutter::waitingFor());
    fail(why);
}

void sendCommand(uint8_t command, Step next)
{
    if (!writeCommand(command, next))
        failAtStep("the SoftDevice refused");
}

void notOnThisCamera(const char *why)
{
    found = Found::No;
    logger::transient("shutter: not on this camera - %s", why);
    enter(Step::Idle);
}

void ready()
{
    found = Found::Yes;
    logger::transient("shutter: ready");
    enter(Step::Idle);
}

void findService()
{
    enter(Step::Service);
    if (!camera_link::findShutterService(place))
        notOnThisCamera("search refused by the SoftDevice");
}

void enableAnswers(uint16_t cccdHandle)
{
    memcpy(txData, camera_link::CCCD_NOTIFICATIONS, sizeof(txData));
    enter(Step::EnableAnswers);
    writing = camera_link::write(cccdHandle, txData, sizeof(txData));
    if (!writing)
        ready(); // the camera may answer without it, as the S5II does (docs/PROTOCOL.md)
}

void searchDescriptors(uint16_t from)
{
    enter(Step::Descriptors);
    if (!camera_link::findDescriptors(from, serviceEnd))
        ready(); // as enableAnswers()
}

void findCharacteristics(uint16_t from)
{
    if (!camera_link::findShutterCharacteristics(place, from, serviceEnd))
        notOnThisCamera("characteristic search refused by the SoftDevice");
}

void onServiceFound(const camera_link::Event &event)
{
    if (!event.service.found) {
        notOnThisCamera(event.status == BLE_GATT_STATUS_SUCCESS ||
                                event.status == BLE_GATT_STATUS_ATTERR_ATTRIBUTE_NOT_FOUND
                            ? "no such service"
                            : "the service search failed");
        return;
    }
    serviceEnd = event.service.endHandle;
    enter(Step::Characteristics);
    findCharacteristics(event.service.startHandle);
}

void onCharacteristicsFound(const camera_link::Event &event)
{
    for (uint8_t i = 0; i < event.characteristics.shutterCount; i++) {
        const camera_link::FoundShutterCharacteristic &entry = event.characteristics.shutterList[i];
        if (entry.which == camera_link::SHUTTER_COMMAND && (entry.properties & camera_link::PROPERTY_WRITE) != 0)
            commandHandle = entry.valueHandle;
        else if (entry.which == camera_link::SHUTTER_ANSWER && (entry.properties & camera_link::PROPERTY_NOTIFY) != 0)
            answerHandle = entry.valueHandle;
    }
    const uint16_t last = event.characteristics.lastHandle;
    if (event.status == BLE_GATT_STATUS_SUCCESS && last != 0 && last < serviceEnd) {
        findCharacteristics(last + 1);
        return;
    }
    if (commandHandle == 0 || answerHandle == 0)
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

// Moves on once an enter has both its write response and its answer: 00 goes on, another one ends the photo.
void afterEnter()
{
    if (writing || !answered)
        return;
    noteAnswered();
    if (answer != lumix::SHUTTER_ANSWER_OK) {
        char what[40];
        snprintf(what, sizeof(what), "the camera answered 0x%02x to", answer);
        failAtStep(what);
    } else if (step == Step::EnterFirst) {
        sendCommand(lumix::SHUTTER_ENTER_SECOND, Step::EnterSecond);
    } else {
        sendCommand(lumix::SHUTTER_DOWN, Step::Down);
    }
}

void onWritten(uint16_t status)
{
    if (status != BLE_GATT_STATUS_SUCCESS && step != Step::EnableAnswers && step != Step::Leave) {
        char what[32];
        snprintf(what, sizeof(what), "refused (GATT 0x%04x) at", status);
        failAtStep(what);
        return;
    }
    if (step == Step::Down || step == Step::Up || step == Step::Leave)
        noteAnswered();
    switch (step) {
    case Step::EnableAnswers:
        if (status != BLE_GATT_STATUS_SUCCESS)
            logger::transient("shutter: answers not enabled (GATT 0x%04x) - going on", status);
        ready();
        return;
    case Step::EnterFirst:
        entered = true; // the camera accepted it: leave it at the end of the photo
        afterEnter();
        return;
    case Step::EnterSecond:
        afterEnter();
        return;
    case Step::Down:
        enter(Step::Held);
        return;
    case Step::Up:
        logger::transient("shutter: the camera accepted it");
        finishWith(Outcome::Accepted);
        enter(Step::Settling);
        return;
    case Step::Leave:
        if (status != BLE_GATT_STATUS_SUCCESS)
            logger::transient("shutter: leaving refused (GATT 0x%04x)", status);
        enter(Step::Idle);
        logTimes();
        return;
    default:
        return;
    }
}

// Whether a request without an answer has used up its limit.
bool overdue(uint32_t now)
{
    const bool searching = step == Step::Service || step == Step::Characteristics || step == Step::Descriptors;
    return (writing || searching) && now - stepStart >= camera_link::REQUEST_TIMEOUT_MS;
}

} // namespace

namespace shutter {

void reset()
{
    found = Found::Unknown;
    commandHandle = answerHandle = serviceEnd = 0;
    step = Step::Idle;
    writing = answered = entered = false;
    wanted = again = false;
    timesCount = 0;
}

void connectionStarted(camera_link::ShutterPlace newPlace)
{
    reset();
    place = newPlace;
}

void connectionEnded()
{
    if (wanted) {
        if (step == Step::Idle)
            logger::line("shutter: refused - the connection ended");
        else
            logger::line("shutter: refused - the connection ended at %s", shutter::waitingFor());
        outcome = Outcome::Refused;
    }
    reset();
}

void request()
{
    if (step == Step::Down || step == Step::Held || step == Step::Up) {
        logger::line("shutter: ignored - the shutter is down");
    } else if (!wanted) {
        wanted = true; // also before the leave: the camera is still entered
    } else if (!again) {
        again = true;
    } else {
        logger::line("shutter: ignored - another photo waits already");
    }
}

void refuse(const char *why)
{
    logger::line("shutter: refused - %s", why);
    outcome = Outcome::Refused;
}

Status poll(uint32_t now)
{
    if (step == Step::Idle && wanted) {
        if (found == Found::Unknown)
            findService();
        else if (found == Found::Yes)
            sendCommand(lumix::SHUTTER_ENTER_FIRST, Step::EnterFirst);
        else {
            logger::line("shutter: not supported by this camera");
            finishWith(Outcome::Refused);
        }
    } else if ((step == Step::EnterFirst || step == Step::EnterSecond) && !writing &&
               now - stepStart >= ANSWER_TIMEOUT_MS) {
        failAtStep("the camera does not answer");
    } else if (step == Step::Held && now - stepStart >= DOWN_MS) {
        sendCommand(lumix::SHUTTER_UP, Step::Up);
    } else if (step == Step::Settling && wanted) { // the camera is entered: press at once
        logTimes();
        sendCommand(lumix::SHUTTER_DOWN, Step::Down);
    } else if (step == Step::Settling && now - stepStart >= LEAVE_AFTER_MS) {
        leave();
    }
    if (step == Step::Idle || step == Step::Held || step == Step::Settling) // no request under way: locations may go
        return Status::Free;
    return overdue(now) ? Status::NoAnswer : Status::Busy;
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
        if (step == Step::EnterFirst || step == Step::EnterSecond)
            afterEnter();
        return true;
    default:
        return false;
    }
}

const char *waitingFor()
{
    switch (step) {
    case Step::EnterFirst:
        return "01";
    case Step::EnterSecond:
        return "02";
    case Step::Down:
    case Step::Held:
        return "04";
    case Step::Up:
    case Step::Settling:
        return "05";
    case Step::Leave:
        return "03";
    default:
        return "the search";
    }
}

Outcome takeOutcome()
{
    const Outcome result = outcome;
    outcome = Outcome::None;
    return result;
}

} // namespace shutter
