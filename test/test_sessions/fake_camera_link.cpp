// The fake of camera_link (fake.h): the requests of the state machines go to a test camera that
// answers at once through the event queue, as the real camera_link turns the SoftDevice's events
// into Events. As there: connect() drops the events of an earlier connection, connected() is true
// from the Connected event until the Disconnected one, and requests without a connection are refused.
// close() only asks for the end, as sd_ble_gap_disconnect() does: the connection stays until its
// Disconnected, at least one connection event later.
#include <stdio.h>
#include <string.h>

#include <deque>
#include <iterator>
#include <map>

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
bool dropNext = false;       // loseNextEvent()
bool dieOnFirstRequest = false; // Answer::NotEstablished: the camera sends nothing after connecting
bool cccdAsked = false;      // Descriptors::CccdInSecondAnswer: the first answer had none
uint32_t lost = 0;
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

void queueAt(uint32_t readableAtMs, const camera_link::Event &event)
{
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

// What every request does first: refused without a connection; the camera may end the
// connection or stay silent. True if the request gets its answer.
bool answers(Request request, uint16_t handle, bool *accepted)
{
    *accepted = open() && !closing;
    if (!*accepted)
        return false;
    if (dieOnFirstRequest) {
        dieOnFirstRequest = false;
        endConnection(BLE_HCI_CONN_FAILED_TO_BE_ESTABLISHED);
        return false;
    }
    if (matches(camera.disconnectAt, request, handle)) {
        endConnection(camera.disconnectReason);
        return false;
    }
    return !matches(camera.silent, request, handle);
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

void resetCameraLink()
{
    events.clear();
    linkOpen = false;
    closing = false;
    wanted = false;
    dropNext = false;
    dieOnFirstRequest = false;
    cccdAsked = false;
    writtenData.clear();
    camera = Camera();
    requestMs = 0;
    answerMs = 0;
    requests.clear();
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
    camera_link::Event event = made(camera_link::EventType::Notified);
    event.read.handle = handle;
    event.read.length = 1;
    event.read.data[0] = value;
    queue(event);
}

void endConnection(uint8_t reason)
{
    if (!open())
        return;
    linkOpen = false; // camera_link clears its handle before it queues the event
    closing = false;
    queue(made(camera_link::EventType::Disconnected, reason));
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

bool connect(const camera_list::Report &)
{
    fake::ask("connect");
    if (fake::open())
        return false;
    fake::events.clear(); // answers from an earlier connection
    fake::wanted = true;
    switch (fake::camera.answer) {
    case fake::Answer::Connects:
    case fake::Answer::NotEstablished:
        fake::linkOpen = true;
        fake::dieOnFirstRequest = fake::camera.answer == fake::Answer::NotEstablished;
        fake::queue(fake::made(EventType::Connected));
        break;
    case fake::Answer::NoAnswer:
        break;
    }
    return true;
}

bool connected()
{
    return fake::open();
}

bool close()
{
    fake::ask("close");
    fake::wanted = false;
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
        event.mtu = 57; // what the S5II grants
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

bool findNewerCharacteristics(uint16_t, uint16_t)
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
        fake::addNewer(&event, GPS_MODE, fake::GPS_MODE, PROPERTY_WRITE);
        fake::addNewer(&event, GPS_NOTIFY, fake::GPS_NOTIFY, PROPERTY_NOTIFY);
        fake::addNewer(&event, LOCATION, fake::LOCATION, PROPERTY_WRITE);
        event.characteristics.lastHandle = fake::SERVICE_END; // the end of the service ends the discovery
        fake::queue(event);
    }
    return accepted;
}

bool findOlderCharacteristics(uint16_t, uint16_t)
{
    fake::ask("older characteristics");
    bool accepted = false;
    if (fake::answers(Request::Characteristics, 0, &accepted)) {
        Event event = fake::made(EventType::CharacteristicsFound);
        const bool plain = fake::camera.dialect == fake::Dialect::OlderPlain;
        fake::addOlder(&event, OLDER_KEY, fake::OLDER_KEY, PROPERTY_READ);
        if (!plain) {
            fake::addOlder(&event, OLDER_DEVICE_ID, fake::OLDER_DEVICE_ID, PROPERTY_WRITE);
            fake::addOlder(&event, OLDER_DEVICE_NAME, fake::OLDER_DEVICE_NAME, PROPERTY_WRITE);
        }
        fake::addOlder(&event, OLDER_CAMERA_NAME, fake::OLDER_CAMERA_NAME, PROPERTY_READ);
        fake::addOlder(&event, OLDER_CAMERA_TEXT, fake::OLDER_CAMERA_TEXT, PROPERTY_READ);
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
        fake::answers(Request::Write, handle, &accepted) || (accepted && !withResponse && fake::open());
    if (answered) {
        fake::writtenData[handle] = std::vector<uint8_t>(data, data + length);
        const uint16_t status = withResponse ? fake::status(Request::Write, handle) : BLE_GATT_STATUS_SUCCESS;
        fake::queue(fake::made(EventType::WriteDone, status));
        if (handle == fake::knownAfter() && status == BLE_GATT_STATUS_SUCCESS && fake::camera.knowsCard)
            fake::notify(fake::camera.knownOn, lumix::OLDER_KNOWN);
    }
    return accepted;
}

uint32_t lostEvents()
{
    return fake::lost;
}

} // namespace camera_link
