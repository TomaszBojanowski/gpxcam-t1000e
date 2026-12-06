// The fake of camera_link (fake.h): the requests of the state machines go to a test camera that
// answers at once through the event queue, as the real camera_link turns the SoftDevice's events
// into Events. As there: connect() drops the events of an earlier connection, connected() is true
// from the Connected event until the Disconnected one, and requests without a connection are refused.
// close() only asks for the end, as sd_ble_gap_disconnect() does: the connection stays until its
// Disconnected, at least one connection event later.
#include "log.h" // before the system headers: their LINE_MAX macro would break logger::LINE_MAX

#include <stdio.h>
#include <string.h>

#include <deque>
#include <iterator>
#include <map>

#include <Arduino.h>
#include <ble_hci.h>

#include "camera_link.h"
#include "fake.h"

namespace fake {

namespace {

struct Queued {
    uint32_t readableAtMs;
    camera_link::Event event;
};
std::deque<Queued> events;
bool linkOpen = false;
bool closing = false;        // close() asked for the end, its Disconnected comes at closedAtMs
uint32_t closedAtMs = 0;
bool wanted = false;         // connect() since the last close(), as camera_link's connectionWanted
bool connectPending = false; // connect() before its connection or close()
uint32_t connectedAtMs = 0;  // when the connection under way is up
bool onceNotified = false;    // ONCE_NOTIFY, in this connection
uint32_t nextPeriodicMs = 0;  // PERIODIC_NOTIFY
bool dropNext = false;       // loseNextEvent()
bool dieOnFirstRequest = false; // Answer::NotEstablished: the camera sends nothing after connecting
bool cccdAsked = false;      // Descriptors::CccdInSecondAnswer: the first answer had none
uint32_t lost = 0;
// The GATT request under way, as the SoftDevice has it: until its answer comes (a silent camera's never does).
bool requestOpen = false;
bool requestAnswered = false;
uint32_t requestDoneMs = 0; // with requestAnswered: when the answer comes
std::map<uint16_t, std::vector<uint8_t>> writtenData; // the last write to each value handle

void ask(const char *what, uint16_t handle = 0)
{
    advance(requestMs);
    char text[40];
    if (handle != 0)
        snprintf(text, sizeof(text), "%s %04x", what, handle);
    else
        snprintf(text, sizeof(text), "%s", what);
    requests.push_back(text);
}

bool answersRequest(camera_link::EventType type)
{
    using camera_link::EventType;
    return type != EventType::Connected && type != EventType::Disconnected && type != EventType::Notified &&
           type != EventType::SecurityRequest && type != EventType::GattTimeout;
}

void queueAt(uint32_t readableAtMs, const camera_link::Event &event)
{
    if (answersRequest(event.type)) {
        requestAnswered = true;
        requestDoneMs = readableAtMs;
    }
    if (dropNext) {
        dropNext = false;
        lost++;
        return;
    }
    events.push_back({readableAtMs, event});
}

void queue(const camera_link::Event &event)
{
    queueAt(now() + answerMs, event);
}

// The connection as camera_link has it: open until the BLE task takes the Disconnected of a close().
bool open()
{
    if (closing && (int32_t)(now() - closedAtMs) >= 0) {
        linkOpen = false;
        closing = false;
    }
    return linkOpen;
}

bool up()
{
    return open() && (int32_t)(now() - connectedAtMs) >= 0;
}

camera_link::Event made(camera_link::EventType type, uint16_t status = BLE_GATT_STATUS_SUCCESS)
{
    camera_link::Event event = {};
    event.type = type;
    event.status = status;
    return event;
}

bool matches(const Trigger &trigger, Request request, uint16_t handle)
{
    return trigger.request == request && (trigger.handle == 0 || trigger.handle == handle);
}

bool requestUnderWay()
{
    return requestOpen && !(requestAnswered && (int32_t)(now() - requestDoneMs) >= 0);
}

// What every request does first: refused without a connection, and while another one has no answer yet (NRF_ERROR_BUSY,
// ble_gattc.h; not a write command, which is no request); the camera may end the connection or stay silent. True if
// the request gets its answer.
bool answers(Request request, uint16_t handle, bool *accepted, bool command = false)
{
    *accepted = up() && !closing && (command || !requestUnderWay());
    if (*accepted && matches(camera.deny, request, handle)) {
        if (camera.deny.skip == 0)
            *accepted = false;
        else
            camera.deny.skip--;
    }
    if (!*accepted)
        return false;
    if (!command) {
        requestOpen = true;
        requestAnswered = false;
    }
    if (dieOnFirstRequest) {
        dieOnFirstRequest = false;
        endConnection(BLE_HCI_CONN_FAILED_TO_BE_ESTABLISHED);
        return false;
    }
    if (matches(camera.disconnectAt, request, handle)) {
        if (camera.disconnectAt.skip == 0) {
            endConnection(camera.disconnectReason);
            return false;
        }
        camera.disconnectAt.skip--;
    }
    if (matches(camera.silent, request, handle)) {
        if (camera.silent.skip == 0)
            return false;
        camera.silent.skip--;
    }
    return true;
}

uint16_t status(Request request, uint16_t handle)
{
    if (!matches(camera.refuse, request, handle))
        return BLE_GATT_STATUS_SUCCESS;
    if (camera.refuse.skip > 0) {
        camera.refuse.skip--;
        return BLE_GATT_STATUS_SUCCESS;
    }
    return camera.refuseStatus;
}

void addNewer(camera_link::Event *event, camera_link::NewerCharacteristic which, uint16_t handle, uint8_t properties)
{
    event->characteristics.list[event->characteristics.count++] = {which, properties, handle};
}

void addOlder(camera_link::Event *event, camera_link::OlderCharacteristic which, uint16_t handle, uint8_t properties)
{
    event->characteristics.olderList[event->characteristics.olderCount++] = {which, properties, handle};
}

// With characteristicsInParts: the answer keeps the first three from startHandle on, none is "attribute not found".
template <class Found>
void inParts(camera_link::Event *event, Found *list, uint8_t *count, uint16_t startHandle)
{
    if (!camera.characteristicsInParts)
        return;
    uint8_t kept = 0;
    for (uint8_t i = 0; i < *count && kept < 3; i++)
        if (list[i].valueHandle >= startHandle)
            list[kept++] = list[i];
    *count = kept;
    event->characteristics.lastHandle = kept > 0 ? list[kept - 1].valueHandle : 0;
    if (kept == 0)
        event->status = BLE_GATT_STATUS_ATTERR_ATTRIBUTE_NOT_FOUND;
}

// The test camera's attributes for its GATT list, in handle order: what findAttributes() keeps (camera_link.h)
// and what a read of each declaration returns, UUIDs little-endian as ATT sends them.
struct Attribute {
    uint16_t handle;
    camera_link::AttributeKind kind;
    std::vector<uint8_t> value;
};

std::vector<uint8_t> littleEndian(const uint8_t (&bigEndian)[lumix::UUID_LENGTH])
{
    return std::vector<uint8_t>(std::rbegin(bigEndian), std::rend(bigEndian));
}

void addService(std::vector<Attribute> *table, uint16_t handle, const std::vector<uint8_t> &uuid)
{
    table->push_back({handle, camera_link::AttributeKind::Service, uuid});
}

// The declaration just before the value: its properties (Core Vol 3, Part G, 3.3.1.1), value handle and UUID.
void addCharacteristic(std::vector<Attribute> *table, uint16_t valueHandle, uint8_t properties,
                       const std::vector<uint8_t> &uuid)
{
    std::vector<uint8_t> declaration = {properties, (uint8_t)(valueHandle & 0xFF), (uint8_t)(valueHandle >> 8)};
    declaration.insert(declaration.end(), uuid.begin(), uuid.end());
    table->push_back({(uint16_t)(valueHandle - 1), camera_link::AttributeKind::Characteristic, declaration});
}

constexpr uint8_t READ = 0x02, WRITE_NO_RESPONSE = 0x04, WRITE = 0x08, NOTIFY = 0x10;
constexpr uint8_t OLDER_SERVICE_UUID[lumix::UUID_LENGTH] = {0x05, 0x4a, 0xc6, 0x20, 0x32, 0x14, 0x11, 0xe6,
                                                            0xac, 0x0d, 0x00, 0x02, 0xa5, 0xd5, 0xc5, 0x1b};

std::vector<Attribute> attributeTable()
{
    std::vector<Attribute> table;
    const bool plain = camera.dialect == Dialect::OlderPlain;
    addService(&table, OLDER_SERVICE, littleEndian(OLDER_SERVICE_UUID));
    addCharacteristic(&table, OLDER_KEY, READ, littleEndian(lumix::OLDER_KEY_UUID));
    if (!plain) {
        addCharacteristic(&table, OLDER_DEVICE_ID, WRITE, littleEndian(lumix::OLDER_DEVICE_ID_UUID));
        addCharacteristic(&table, OLDER_DEVICE_NAME, WRITE, littleEndian(lumix::OLDER_DEVICE_NAME_UUID));
    }
    addCharacteristic(&table, OLDER_CAMERA_NAME, READ, littleEndian(lumix::OLDER_CAMERA_NAME_UUID));
    addCharacteristic(&table, OLDER_CAMERA_TEXT, READ, littleEndian(lumix::OLDER_CAMERA_TEXT_UUID));
    addCharacteristic(&table, OLDER_TIME, WRITE, littleEndian(lumix::OLDER_TIME_UUID));
    addCharacteristic(&table, OLDER_TIME_NOTIFY, NOTIFY, littleEndian(lumix::OLDER_TIME_NOTIFY_UUID));
    addCharacteristic(&table, OLDER_LOCATION, WRITE, littleEndian(lumix::OLDER_LOCATION_UUID));
    addCharacteristic(&table, OLDER_LOCATION_NOTIFY, NOTIFY, littleEndian(lumix::OLDER_LOCATION_NOTIFY_UUID));
    if (plain) {
        table.push_back({OLDER_LOCATION_NOTIFY_CCCD, camera_link::AttributeKind::Cccd, {}});
        const uint8_t write = WRITE | (camera.plainWithoutResponse ? WRITE_NO_RESPONSE : 0);
        if (camera.plainIdentifier)
            addCharacteristic(&table, OLDER_PLAIN_DEVICE_ID, write, littleEndian(lumix::OLDER_PLAIN_DEVICE_ID_UUID));
        addCharacteristic(&table, OLDER_PLAIN_DEVICE_NAME, write, littleEndian(lumix::OLDER_PLAIN_DEVICE_NAME_UUID));
    }
    if (camera.largeGatt) { // ten made-up services of nine characteristics each after it
        for (uint8_t s = 0; s < 10; s++) {
            const uint16_t start = (uint16_t)(0x0100 + s * 0x20);
            addService(&table, start, {0xf0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, s, 0xf0});
            for (uint8_t c = 0; c < 9; c++)
                addCharacteristic(&table, (uint16_t)(start + 2 + 2 * c), READ,
                                  {0xc0, c, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, s, 0xf0});
        }
    }
    return table;
}

// The properties of the characteristic whose value is at this handle, as the camera lists them to the card
// (camera_link::PROPERTY_*); a descriptor (a CCCD) or any other handle takes a write with a response.
uint8_t writeProperties(uint16_t handle)
{
    using namespace camera_link;
    const bool plain = camera.dialect == Dialect::OlderPlain;
    if (handle == DEVICE_ID || handle == APP_NAME || handle == DEVICE_NAME || handle == TIME)
        return PROPERTY_WRITE;
    if (handle == GPS_MODE)
        return camera.gpsMode;
    if (handle == LOCATION)
        return camera.location;
    if (handle == KEY || handle == OLDER_KEY || handle == OLDER_CAMERA_NAME || handle == OLDER_CAMERA_TEXT)
        return PROPERTY_READ;
    if (handle == GPS_NOTIFY)
        return camera.gpsNotify;
    if (handle == OLDER_TIME_NOTIFY || handle == OLDER_LOCATION_NOTIFY)
        return PROPERTY_NOTIFY;
    if (plain && (handle == OLDER_PLAIN_DEVICE_ID || handle == OLDER_PLAIN_DEVICE_NAME))
        return PROPERTY_WRITE | (camera.plainWithoutResponse ? PROPERTY_WRITE_NO_RESPONSE : 0);
    if (handle == shutterCommandHandle())
        return camera.shutterCommandProperties;
    if (handle == shutterAnswerHandle())
        return camera.shutterAnswerProperties;
    return PROPERTY_WRITE;
}

// The write after which a camera that knows the card sends 01: the device name of its introduction by default.
uint16_t knownAfter()
{
    if (camera.knownAfter != 0)
        return camera.knownAfter;
    return camera.dialect == Dialect::OlderPlain ? OLDER_PLAIN_DEVICE_NAME : OLDER_DEVICE_NAME;
}

} // namespace

const uint8_t SERIAL[lumix::SERIAL_LENGTH] = {0x12, 0x34, 0x56, 0x78, 0x9a};
Camera camera;
uint32_t requestMs = 0;
uint32_t answerMs = 0;
std::vector<std::string> requests;
camera_list::Report connectedTo = {};
std::vector<uint8_t> shutterWrites;
bool shutterEnabled = false; // its CCCD, of the connection

void resetCameraLink()
{
    events.clear();
    linkOpen = false;
    requestOpen = false;
    closing = false;
    wanted = false;
    connectPending = false;
    dropNext = false;
    dieOnFirstRequest = false;
    cccdAsked = false;
    writtenData.clear();
    camera = Camera();
    requestMs = 0;
    answerMs = 0;
    requests.clear();
    connectedTo = {};
    shutterWrites.clear();
    shutterEnabled = false;
}

std::vector<uint8_t> written(uint16_t handle)
{
    const auto found = writtenData.find(handle);
    return found == writtenData.end() ? std::vector<uint8_t>() : found->second;
}

int askedCount(const char *request)
{
    int count = 0;
    for (const std::string &asked : requests)
        count += asked == request;
    return count;
}

bool linkUp()
{
    return open() && !closing;
}

bool connectionWanted()
{
    return wanted;
}

camera_list::Report cameraIn(uint8_t state)
{
    camera_list::Report report = {};
    memcpy(report.camera.serial, SERIAL, sizeof(report.camera.serial));
    report.camera.state = state;
    report.rssi = -50;
    report.kind = advert_kind::Kind::Connectable;
    return report;
}

void notify(uint16_t handle, uint8_t value)
{
    notify(handle, std::vector<uint8_t>{value});
}

void notify(uint16_t handle, const std::vector<uint8_t> &data)
{
    camera_link::Event event = made(camera_link::EventType::Notified);
    event.read.handle = handle;
    event.read.length = (uint8_t)min(data.size(), camera_link::MAX_READ_LENGTH);
    memcpy(event.read.data, data.data(), event.read.length);
    queue(event);
}

// The answers the camera has not sent yet do not come any more.
void dropUnsentAnswers()
{
    while (!events.empty() && (int32_t)(events.back().readableAtMs - now()) > 0)
        events.pop_back();
}

uint16_t shutterCommandHandle()
{
    return camera.dialect == Dialect::Newer ? NEWER_SHUTTER_COMMAND : SHUTTER_COMMAND;
}

uint16_t shutterAnswerHandle()
{
    return camera.dialect == Dialect::Newer ? NEWER_SHUTTER_ANSWER : SHUTTER_ANSWER;
}

uint16_t shutterCccdHandle()
{
    return camera.dialect == Dialect::Newer ? NEWER_SHUTTER_ANSWER_CCCD : SHUTTER_ANSWER_CCCD;
}

uint16_t shutterLateCccdHandle()
{
    return camera.dialect == Dialect::Newer ? NEWER_SHUTTER_LATE_CCCD : SHUTTER_LATE_CCCD;
}

const char *shutterServiceAsked()
{
    return camera.dialect == Dialect::Newer ? "newer shutter service" : "shutter service";
}

// What the camera does with a command of the shutter: the enter commands get an answer, the others none
// (docs/PROTOCOL.md). Without its CCCD the camera that needs one answers nothing.
void shutterCommand(uint8_t command)
{
    shutterWrites.push_back(command);
    const bool enabled = !camera.shutterNeedsCccd || shutterEnabled;
    if (!enabled || (command != lumix::SHUTTER_ENTER_FIRST && command != lumix::SHUTTER_ENTER_SECOND))
        return;
    const uint8_t answer = camera.shutterAnswers[command == lumix::SHUTTER_ENTER_FIRST ? 0 : 1];
    if (answer != 0xFF)
        notify(shutterAnswerHandle(), answer);
}

void endConnection(uint8_t reason)
{
    if (!open())
        return;
    dropUnsentAnswers();
    linkOpen = false; // camera_link clears its handle before it queues the event
    closing = false;
    connectPending = false;
    queue(made(camera_link::EventType::Disconnected, reason));
}

bool connecting()
{
    return connectPending && !up();
}

void cameraTick()
{
    if (!up() || closing || camera.dialect != Dialect::Newer)
        return;
    if (!onceNotified) {
        onceNotified = true;
        notify(ONCE_NOTIFY, 0x01);
    }
    if ((int32_t)(now() - nextPeriodicMs) >= 0) {
        nextPeriodicMs += PERIODIC_NOTIFY_MS;
        notify(PERIODIC_NOTIFY, 0x01);
    }
}

void loseNextEvent()
{
    dropNext = true;
}

void askForEncryption()
{
    queue(made(camera_link::EventType::SecurityRequest));
}

void gattTimeout()
{
    dropUnsentAnswers();
    queue(made(camera_link::EventType::GattTimeout));
}

} // namespace fake

namespace camera_link {

using fake::Request;

bool nextEvent(Event *event)
{
    if (fake::events.empty() || (int32_t)(fake::now() - fake::events.front().readableAtMs) < 0)
        return false;
    *event = fake::events.front().event;
    fake::events.pop_front();
    return true;
}

bool connect(const camera_list::Report &report)
{
    fake::ask("connect");
    fake::connectedTo = report;
    if (fake::open())
        return false;
    fake::events.clear(); // answers from an earlier connection
    fake::requestOpen = false;
    fake::shutterEnabled = false;
    if (fake::camera.answer == fake::Answer::ConnectRefused)
        return false;
    fake::wanted = true;
    fake::connectPending = true;
    switch (fake::camera.answer) {
    case fake::Answer::Connects:
    case fake::Answer::NotEstablished:
        fake::linkOpen = true;
        fake::connectedAtMs = fake::now() + fake::CONNECT_MS;
        fake::onceNotified = false;
        fake::nextPeriodicMs = fake::connectedAtMs + fake::PERIODIC_NOTIFY_MS;
        fake::dieOnFirstRequest = fake::camera.answer == fake::Answer::NotEstablished;
        fake::queueAt(fake::connectedAtMs + fake::answerMs, fake::made(EventType::Connected));
        // As camera_link.cpp's poll(): the parameters of each connection, as the S5II has them.
        logger::transient("camera: connection interval 48.75 ms, latency 0, supervision timeout 5000 ms");
        break;
    case fake::Answer::NoAnswer:
    case fake::Answer::ConnectRefused:
        break;
    }
    return true;
}

bool connected()
{
    return fake::up();
}

bool close()
{
    fake::ask("close");
    fake::wanted = false;
    fake::connectPending = false;
    if (!fake::open() || fake::closing)
        return false; // as sd_ble_gap_disconnect(): already disconnecting
    fake::closing = true;
    const uint32_t closeMs = fake::camera.closeMs > fake::CLOSE_MS ? fake::camera.closeMs : fake::CLOSE_MS;
    fake::closedAtMs = fake::now() + (fake::answerMs > closeMs ? fake::answerMs : closeMs);
    fake::queueAt(fake::closedAtMs, fake::made(EventType::Disconnected, BLE_HCI_LOCAL_HOST_TERMINATED_CONNECTION));
    return true;
}

bool exchangeMtu(uint16_t)
{
    fake::ask("mtu");
    bool accepted = false;
    if (fake::answers(Request::Mtu, 0, &accepted)) {
        Event event = fake::made(EventType::MtuExchanged);
        event.mtu = fake::camera.mtu;
        fake::queue(event);
    }
    return accepted;
}

bool findService()
{
    fake::ask("service");
    bool accepted = false;
    if (fake::answers(Request::Service, 0, &accepted)) {
        if (fake::matches(fake::camera.refuse, Request::Service, 0)) {
            fake::queue(fake::made(EventType::ServiceFound, fake::camera.refuseStatus));
        } else if (fake::camera.dialect != fake::Dialect::Newer) {
            fake::queue(fake::made(EventType::ServiceFound, BLE_GATT_STATUS_ATTERR_ATTRIBUTE_NOT_FOUND));
        } else {
            Event event = fake::made(EventType::ServiceFound);
            event.service = {true, fake::SERVICE_START, fake::SERVICE_END};
            fake::queue(event);
        }
    }
    return accepted;
}

bool findNewerCharacteristics(uint16_t startHandle, uint16_t)
{
    fake::ask("characteristics");
    bool accepted = false;
    if (fake::answers(Request::Characteristics, 0, &accepted)) {
        Event event = fake::made(EventType::CharacteristicsFound);
        fake::addNewer(&event, KEY, fake::KEY, PROPERTY_READ);
        fake::addNewer(&event, DEVICE_ID, fake::DEVICE_ID, PROPERTY_WRITE);
        fake::addNewer(&event, APP_NAME, fake::APP_NAME, PROPERTY_WRITE);
        fake::addNewer(&event, DEVICE_NAME, fake::DEVICE_NAME, PROPERTY_WRITE);
        fake::addNewer(&event, TIME, fake::TIME, PROPERTY_WRITE);
        fake::addNewer(&event, GPS_MODE, fake::GPS_MODE, fake::camera.gpsMode);
        fake::addNewer(&event, GPS_NOTIFY, fake::GPS_NOTIFY, fake::camera.gpsNotify);
        fake::addNewer(&event, LOCATION, fake::LOCATION, fake::camera.location);
        event.characteristics.lastHandle = fake::SERVICE_END; // the end of the service ends the discovery
        fake::inParts(&event, event.characteristics.list, &event.characteristics.count, startHandle);
        fake::queue(event);
    }
    return accepted;
}

bool findOlderCharacteristics(uint16_t startHandle, uint16_t)
{
    fake::ask("older characteristics");
    bool accepted = false;
    if (fake::answers(Request::Characteristics, 0, &accepted)) {
        Event event = fake::made(EventType::CharacteristicsFound);
        const bool plain = fake::camera.dialect == fake::Dialect::OlderPlain;
        if (fake::camera.cameraReads || !plain)
            fake::addOlder(&event, OLDER_KEY, fake::OLDER_KEY, PROPERTY_READ);
        if (!plain) {
            fake::addOlder(&event, OLDER_DEVICE_ID, fake::OLDER_DEVICE_ID, PROPERTY_WRITE);
            fake::addOlder(&event, OLDER_DEVICE_NAME, fake::OLDER_DEVICE_NAME, PROPERTY_WRITE);
        }
        if (fake::camera.cameraReads) {
            fake::addOlder(&event, OLDER_CAMERA_NAME, fake::OLDER_CAMERA_NAME, PROPERTY_READ);
            fake::addOlder(&event, OLDER_CAMERA_TEXT, fake::OLDER_CAMERA_TEXT, PROPERTY_READ);
        }
        fake::addOlder(&event, OLDER_TIME, fake::OLDER_TIME, PROPERTY_WRITE);
        fake::addOlder(&event, OLDER_TIME_NOTIFY, fake::OLDER_TIME_NOTIFY, PROPERTY_NOTIFY);
        fake::addOlder(&event, OLDER_LOCATION, fake::OLDER_LOCATION, PROPERTY_WRITE);
        fake::addOlder(&event, OLDER_LOCATION_NOTIFY, fake::OLDER_LOCATION_NOTIFY, PROPERTY_NOTIFY);
        if (plain) {
            const uint8_t write = PROPERTY_WRITE | (fake::camera.plainWithoutResponse ? PROPERTY_WRITE_NO_RESPONSE : 0);
            if (fake::camera.plainIdentifier)
                fake::addOlder(&event, OLDER_PLAIN_DEVICE_ID, fake::OLDER_PLAIN_DEVICE_ID, write);
            fake::addOlder(&event, OLDER_PLAIN_DEVICE_NAME, fake::OLDER_PLAIN_DEVICE_NAME, write);
        }
        event.characteristics.lastHandle = 0xFFFF; // the last handle ends the discovery
        fake::inParts(&event, event.characteristics.olderList, &event.characteristics.olderCount, startHandle);
        fake::queue(event);
    }
    return accepted;
}

bool findShutterService(ShutterPlace place)
{
    const bool newer = place == ShutterPlace::Newer;
    fake::ask(newer ? "newer shutter service" : "shutter service");
    bool accepted = false;
    if (fake::answers(Request::ShutterService, 0, &accepted)) {
        if (fake::matches(fake::camera.refuse, Request::ShutterService, 0)) {
            fake::queue(fake::made(EventType::ServiceFound, fake::camera.refuseStatus));
        } else if (newer ? fake::camera.dialect != fake::Dialect::Newer : !fake::camera.shutter) {
            fake::queue(fake::made(EventType::ServiceFound, BLE_GATT_STATUS_ATTERR_ATTRIBUTE_NOT_FOUND));
        } else {
            Event event = fake::made(EventType::ServiceFound);
            const uint16_t end = fake::camera.shutterEnd != 0 ? fake::camera.shutterEnd
                                 : newer                  ? fake::SERVICE_END
                                                          : fake::SHUTTER_SERVICE_END;
            event.service = {true, newer ? fake::SERVICE_START : fake::SHUTTER_SERVICE, end};
            fake::queue(event);
        }
    }
    return accepted;
}

bool findShutterCharacteristics(ShutterPlace place, uint16_t startHandle, uint16_t)
{
    const bool newer = place == ShutterPlace::Newer;
    fake::ask("shutter characteristics");
    bool accepted = false;
    if (fake::answers(Request::ShutterCharacteristics, 0, &accepted)) {
        Event event = fake::made(EventType::CharacteristicsFound);
        const FoundShutterCharacteristic all[] = {
            {SHUTTER_COMMAND, fake::camera.shutterCommandProperties, fake::shutterCommandHandle()},
            {SHUTTER_ANSWER, fake::camera.shutterAnswerProperties, fake::shutterAnswerHandle()}};
        event.characteristics.lastHandle = fake::camera.shutterEnd != 0 ? fake::camera.shutterEnd
                                           : newer                      ? fake::SERVICE_END
                                                                        : fake::SHUTTER_SERVICE_END;
        for (const FoundShutterCharacteristic &entry : all) {
            if (newer && !fake::camera.newerShutter)
                continue;
            if (!fake::camera.shutterInParts || (entry.valueHandle >= startHandle && event.characteristics.shutterCount == 0)) {
                event.characteristics.shutterList[event.characteristics.shutterCount++] = entry;
                if (fake::camera.shutterInParts)
                    event.characteristics.lastHandle = entry.valueHandle;
            }
        }
        if (fake::camera.shutterInParts && event.characteristics.shutterCount == 0) {
            event.characteristics.lastHandle = 0;
            event.status = BLE_GATT_STATUS_ATTERR_ATTRIBUTE_NOT_FOUND;
        }
        fake::queue(event);
    }
    return accepted;
}

bool findDescriptors(uint16_t startHandle, uint16_t)
{
    fake::ask("descriptors", startHandle);
    bool accepted = false;
    if (fake::answers(Request::Descriptors, startHandle, &accepted)) {
        Event event = fake::made(EventType::DescriptorsFound);
        event.descriptors.lastHandle = startHandle;
        if (startHandle == fake::shutterCccdHandle()) { // the shutter's answers
            if (fake::camera.shutterCccdLate)
                ; // another descriptor first
            else if (fake::camera.shutterNeedsCccd)
                event.descriptors.cccdHandle = startHandle;
            else
                event.descriptors.nextCharacteristic = true;
            fake::queue(event);
            return accepted;
        }
        if (startHandle == fake::shutterLateCccdHandle() && fake::camera.shutterCccdLate) {
            event.descriptors.cccdHandle = startHandle;
            fake::queue(event);
            return accepted;
        }
        if (fake::camera.dialect == fake::Dialect::OlderPlain) { // fake.h: a CCCD after the location notify only
            if (startHandle == fake::OLDER_LOCATION_NOTIFY_CCCD)
                event.descriptors.cccdHandle = startHandle;
            else
                event.descriptors.nextCharacteristic = true;
            fake::queue(event);
            return accepted;
        }
        switch (fake::camera.descriptors) {
        case fake::Descriptors::NoCccd: // the S5II: the next characteristic follows the value at once
            event.descriptors.nextCharacteristic = true;
            break;
        case fake::Descriptors::Cccd:
            event.descriptors.cccdHandle = startHandle;
            break;
        case fake::Descriptors::CccdInSecondAnswer:
            if (fake::cccdAsked)
                event.descriptors.cccdHandle = startHandle;
            fake::cccdAsked = true;
            break;
        }
        fake::queue(event);
    }
    return accepted;
}

// Up to 12 attributes an answer (more come with the next search), as camera_link keeps them; a slow camera
// (attributeAnswerMs) one, that much later.
bool findAttributes(uint16_t startHandle, uint16_t)
{
    fake::ask("attributes", startHandle);
    bool accepted = false;
    if (fake::answers(Request::Attributes, startHandle, &accepted)) {
        Event event = fake::made(EventType::AttributesFound);
        const uint8_t perAnswer = fake::camera.attributeAnswerMs > 0 ? 1 : 12;
        for (const fake::Attribute &attribute : fake::attributeTable()) {
            if (attribute.handle < startHandle || event.attributes.count == perAnswer)
                continue;
            event.attributes.list[event.attributes.count++] = {attribute.handle, attribute.kind};
            event.attributes.lastHandle = attribute.handle;
        }
        if (event.attributes.count == 0)
            event.status = BLE_GATT_STATUS_ATTERR_ATTRIBUTE_NOT_FOUND; // past the last attribute
        fake::queueAt(fake::now() + fake::answerMs + fake::camera.attributeAnswerMs, event);
    }
    return accepted;
}

// A declaration reads as the attribute table has it; any other value as the key.
bool read(uint16_t handle)
{
    fake::ask("read", handle);
    bool accepted = false;
    if (fake::answers(Request::Read, handle, &accepted)) {
        Event event = fake::made(EventType::ReadDone, fake::status(Request::Read, handle));
        event.read.handle = handle;
        event.read.length = lumix::KEY_LENGTH;
        const uint8_t key[lumix::KEY_LENGTH] = {0x01, 0x02, 0x03, 0x04}; // docs/PROTOCOL.md's example key
        memcpy(event.read.data, key, sizeof(key));
        for (const fake::Attribute &attribute : fake::attributeTable()) {
            if (attribute.handle == handle && attribute.kind != AttributeKind::Cccd) {
                event.read.length = (uint8_t)attribute.value.size();
                memcpy(event.read.data, attribute.value.data(), attribute.value.size());
            }
        }
        fake::queue(event);
    }
    return accepted;
}

bool write(uint16_t handle, const uint8_t *data, uint16_t length, bool withResponse)
{
    fake::ask(withResponse ? "write" : "write command", handle);
    bool accepted = false;
    // A write command gets no answer: the SoftDevice reports it sent (a success) as long as the connection lasts.
    const bool answered =
        fake::answers(Request::Write, handle, &accepted, !withResponse) || (accepted && !withResponse && fake::open());
    // As an ATT server (Core Vol 3, Part F, 3.4.5): a write request to a value without the write property is refused
    // (Write Not Permitted), a write command to one without write-without-response dropped.
    const uint8_t properties = fake::writeProperties(handle);
    const bool permitted =
        (properties & (withResponse ? PROPERTY_WRITE : PROPERTY_WRITE_NO_RESPONSE)) != 0;
    if (answered && !permitted) {
        fake::queue(fake::made(EventType::WriteDone, withResponse ? BLE_GATT_STATUS_ATTERR_WRITE_NOT_PERMITTED
                                                                 : BLE_GATT_STATUS_SUCCESS));
    } else if (answered) {
        fake::writtenData[handle] = std::vector<uint8_t>(data, data + length);
        const uint16_t status = withResponse ? fake::status(Request::Write, handle) : BLE_GATT_STATUS_SUCCESS;
        const uint16_t cccd = fake::camera.shutterCccdLate ? fake::shutterLateCccdHandle() : fake::shutterCccdHandle();
        if (handle == cccd && status == BLE_GATT_STATUS_SUCCESS)
            fake::shutterEnabled = length == 2 && data[0] == 0x01 && data[1] == 0x00;
        const bool shutterWrite =
            handle == fake::shutterCommandHandle() && status == BLE_GATT_STATUS_SUCCESS && length == 1;
        if (shutterWrite && fake::camera.shutterAnswerFirst)
            fake::shutterCommand(data[0]);
        fake::queue(fake::made(EventType::WriteDone, status));
        if (handle == fake::knownAfter() && status == BLE_GATT_STATUS_SUCCESS && fake::camera.knowsCard)
            fake::notify(fake::camera.knownOn, lumix::OLDER_KNOWN);
        if (shutterWrite && !fake::camera.shutterAnswerFirst)
            fake::shutterCommand(data[0]);
    }
    return accepted;
}

uint32_t lostEvents()
{
    return fake::lost;
}

} // namespace camera_link
