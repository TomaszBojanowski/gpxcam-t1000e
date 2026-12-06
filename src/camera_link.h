// The BLE connection to the camera: GATT client requests made directly with the
// SoftDevice API. Bluefruit's blocking helpers are not used: they wait only 100 ms
// (BLE_GENERIC_TIMEOUT) and create a semaphore on the heap for every call.
// Requests return at once; their results come back as events through a static queue.
// One connection at a time, one GATT request at a time. Loop task only, except
// onBleEvent().
#pragma once

#include <ble.h>
#include <stddef.h>
#include <stdint.h>

#include "camera_list.h"

namespace camera_link {

// The characteristics the card uses (lumix.h, docs/PROTOCOL.md). The first five are needed
// to introduce the card (pairing), the others for the normal work.
enum NewerCharacteristic : uint8_t {
    KEY,
    DEVICE_ID,
    APP_NAME,
    DEVICE_NAME,
    TIME,
    GPS_MODE,
    GPS_NOTIFY,
    LOCATION,
    NEWER_CHARACTERISTIC_COUNT
};
constexpr uint8_t INTRODUCTION_CHARACTERISTICS = TIME + 1;

// The older dialect's characteristics, in the order camera_link registers them (lumix.h). Found
// only on demand (findOlderCharacteristics), so a newer-dialect connection never looks for them.
// The older dialect has no service UUID: these are found across the whole handle range.
enum OlderCharacteristic : uint8_t {
    OLDER_KEY,
    OLDER_DEVICE_ID,
    OLDER_DEVICE_NAME,
    OLDER_CAMERA_NAME,
    OLDER_CAMERA_TEXT,
    OLDER_TIME,
    OLDER_TIME_NOTIFY,
    OLDER_LOCATION,
    OLDER_LOCATION_NOTIFY,
    OLDER_PLAIN_DEVICE_ID,   // on a camera without OLDER_DEVICE_ID (lumix.h)
    OLDER_PLAIN_DEVICE_NAME, // with it
    OLDER_CHARACTERISTIC_COUNT
};

// The shutter's characteristics (lumix.h), in the order camera_link registers them. Found only on demand
// (findShutterService), in their own service.
enum ShutterCharacteristic : uint8_t { SHUTTER_COMMAND, SHUTTER_ANSWER, SHUTTER_CHARACTERISTIC_COUNT };

// Where the camera has them: in the newer dialect's service, or (the older dialect) in a service of their own.
enum class ShutterPlace : uint8_t { Newer, Older };

enum class EventType : uint8_t {
    Connected,
    Disconnected,
    MtuExchanged,
    ServiceFound,         // service.found false: not on the camera
    CharacteristicsFound, // a part of the service; more may follow
    ReadDone,
    WriteDone,
    DescriptorsFound,     // a part of the descriptors after a characteristic; more may follow
    Notified,             // a notification or (confirmed) indication from the camera
    AttributesFound,      // a part of the camera's attributes (findAttributes); more may follow
    GattTimeout,          // no ATT response for 30 s: the link is unusable
    SecurityRequest,      // the camera asked for encryption; not answered (as the gpxcam app)
};

// The longest read kept: a characteristic declaration with a 128-bit UUID (properties, value handle, UUID;
// Bluetooth Core Vol 3, Part G, 3.3.1), for the camera's GATT list (older_session).
constexpr size_t MAX_READ_LENGTH = 19;

// The attributes findAttributes() keeps: the declarations of services and characteristics, and CCCDs.
enum class AttributeKind : uint8_t { Service, Characteristic, Cccd };
struct FoundAttribute {
    uint16_t handle;
    AttributeKind kind;
};
// At most this many in one AttributesFound; the next search starts after the last kept one.
constexpr size_t MAX_ATTRIBUTES = 24;

// ATT MTU of the camera link (as the gpxcam app asks for): the SoftDevice is
// configured for it in bluetooth::begin(), the session asks the camera for it.
constexpr uint16_t MAX_MTU = 185;

struct FoundNewerCharacteristic {
    NewerCharacteristic which;
    uint8_t properties; // PROPERTY_* bits
    uint16_t valueHandle;
};

struct FoundOlderCharacteristic {
    OlderCharacteristic which;
    uint8_t properties; // PROPERTY_* bits
    uint16_t valueHandle;
};

struct FoundShutterCharacteristic {
    ShutterCharacteristic which;
    uint8_t properties; // PROPERTY_* bits
    uint16_t valueHandle;
};

constexpr uint8_t PROPERTY_READ = 0x01;
constexpr uint8_t PROPERTY_WRITE = 0x02; // write with response
constexpr uint8_t PROPERTY_NOTIFY = 0x04;
constexpr uint8_t PROPERTY_INDICATE = 0x08;
constexpr uint8_t PROPERTY_WRITE_NO_RESPONSE = 0x10;

// The values of a Client Characteristic Configuration descriptor (Bluetooth Core Vol 3, Part G, 3.3.3.3).
constexpr uint8_t CCCD_NOTIFICATIONS[] = {0x01, 0x00};
constexpr uint8_t CCCD_INDICATIONS[] = {0x02, 0x00};
constexpr uint16_t CCCD_LENGTH = sizeof(CCCD_NOTIFICATIONS);

// The CCCD value for a characteristic with these properties: notifications when it offers them, otherwise
// indications.
inline const uint8_t *cccdValue(uint8_t properties)
{
    return (properties & PROPERTY_NOTIFY) != 0 ? CCCD_NOTIFICATIONS : CCCD_INDICATIONS;
}

struct Event {
    EventType type;
    uint16_t status; // GATT status (0 = success); for Disconnected the HCI reason
    uint16_t mtu;    // MtuExchanged: the camera's receive MTU
    struct {
        bool found;
        uint16_t startHandle;
        uint16_t endHandle;
    } service;
    struct {
        uint8_t count; // ours among those in this response
        FoundNewerCharacteristic list[NEWER_CHARACTERISTIC_COUNT];
        uint8_t olderCount; // older-dialect ones in this response (only after findOlderCharacteristics)
        FoundOlderCharacteristic olderList[OLDER_CHARACTERISTIC_COUNT];
        uint8_t shutterCount; // shutter ones in this response (only after findShutterCharacteristics)
        FoundShutterCharacteristic shutterList[SHUTTER_CHARACTERISTIC_COUNT];
        uint16_t lastHandle; // the last value handle in this response
    } characteristics;
    struct {
        uint16_t cccdHandle;  // the Client Characteristic Configuration descriptor, 0 if none
        uint16_t lastHandle;  // the last handle in this response
        bool nextCharacteristic; // the next characteristic begins: no more descriptors
    } descriptors;
    struct {
        uint8_t count;
        FoundAttribute list[MAX_ATTRIBUTES];
        uint16_t lastHandle; // where the next search starts after; 0 if this answer had none
    } attributes;
    struct {
        uint16_t handle;
        uint8_t length;
        uint8_t data[MAX_READ_LENGTH];
    } read; // also the data of Notified
};

// Where a characteristic search up to `end` goes on after this answer: from the handle after its last one; 0
// when it has ended (ATT "attribute not found", another error, or the end reached). The caller gives each
// answer its own time limit: a camera answering in several parts may take longer than one in all.
inline uint16_t nextCharacteristicsFrom(const Event &event, uint16_t end)
{
    const uint16_t last = event.characteristics.lastHandle;
    return event.status == BLE_GATT_STATUS_SUCCESS && last != 0 && last < end ? last + 1 : 0;
}

// Where a search for a characteristic's CCCD up to `end` goes on after an answer without one: from the handle after
// its last one; 0 when it has ended (an error, the next characteristic, or the end reached).
inline uint16_t nextDescriptorsFrom(const Event &event, uint16_t end)
{
    const uint16_t last = event.descriptors.lastHandle;
    const bool more = event.status == BLE_GATT_STATUS_SUCCESS && !event.descriptors.nextCharacteristic;
    return more && last != 0 && last < end ? last + 1 : 0;
}

// Registers the service and characteristic UUIDs of both dialects with the SoftDevice. Call once
// after Bluefruit.begin() (which must raise the vendor-UUID count first).
bool begin();

// The 128-bit vendor UUIDs begin() registers: the newer dialect's service, both dialects' characteristics, the base
// of the older shutter's (its service and characteristics), and the newer shutter's characteristics.
constexpr uint8_t VENDOR_UUID_COUNT = 2 + NEWER_CHARACTERISTIC_COUNT + OLDER_CHARACTERISTIC_COUNT +
                                      SHUTTER_CHARACTERISTIC_COUNT;
// How many of them it has registered.
uint8_t registeredUuidCount();

// For bluetooth.cpp, in Bluefruit's BLE task: turns the events of the camera connection
// into Events. Never blocks; an event that does not fit in the queue is counted as lost.
void onBleEvent(const ble_evt_t *event);

// Next event, or false if none. Events left over from an earlier connection are dropped
// by connect().
bool nextEvent(Event *event);

// How long the sessions wait for a connection to come up: with the
// radio listening all the time (connect()) a camera that advertises is reached well within it,
// and pairing tries again at once on the camera's next advertisement.
constexpr uint32_t CONNECT_TIMEOUT_MS = 5000;

// How long the sessions and the link wait for an answer: to the MTU exchange, and to every other
// request of a connection (a discovery, a read, a write).
constexpr uint32_t MTU_TIMEOUT_MS = 3000;
constexpr uint32_t REQUEST_TIMEOUT_MS = 5000;

// The log line for a SecurityRequest event, in any session or the link.
constexpr const char *SECURITY_REQUEST_LINE = "camera: asked for encryption - not answered (as the gpxcam app)";

// Why a session or the link ends when connected() turns false without a Disconnected event (the event
// queue was full, lostEvents()).
constexpr const char *LOST_WITHOUT_EVENT = "the connection ended without its event";

// Starts connecting to the camera of the report (its address and type), with the phone's
// connection parameters (camera_link.cpp), the radio listening all the time until it connects.
// Scanning must be off. False if the SoftDevice refused.
bool connect(const camera_list::Report &camera);
bool connected();
// Gives the connection up, whatever its state: one being made is cancelled (if it comes up all the same
// it is closed at once, camera_link.cpp), an open one is closed. True if a Disconnected event follows.
bool close();

// The requests below need a connection; false if the SoftDevice refused.
bool exchangeMtu(uint16_t mtu);
bool findService();
bool findNewerCharacteristics(uint16_t startHandle, uint16_t endHandle);
// Like findNewerCharacteristics, but the CharacteristicsFound events match the older dialect into
// Event::characteristics::olderList instead. For the older-dialect session, which has no service
// to search within and so reads across the whole handle range. Reset by connect().
bool findOlderCharacteristics(uint16_t startHandle, uint16_t endHandle);
// The service of the shutter (the newer dialect's own, or the older shutter's), and its characteristics in the
// service's range (CharacteristicsFound events with Event::characteristics::shutterList).
bool findShutterService(ShutterPlace place);
bool findShutterCharacteristics(ShutterPlace place, uint16_t startHandle, uint16_t endHandle);
bool findDescriptors(uint16_t startHandle, uint16_t endHandle);
// Every attribute in the range with its type (ATT Find Information), as AttributesFound events: the camera's
// GATT list, read once per pairing (older_session).
bool findAttributes(uint16_t startHandle, uint16_t endHandle);
bool read(uint16_t handle);
// Write with response, or without (a write command: its WriteDone comes once it is sent, always a success).
// The data must stay unchanged until WriteDone.
bool write(uint16_t handle, const uint8_t *data, uint16_t length, bool withResponse = true);

// Events lost because their queue was full, since start: the connection's events and its parameter events
// (poll()).
uint32_t lostEvents();

// Call from loop(): logs the parameters of each connection (interval, latency, supervision
// timeout) and every change of them, and a connection that came up after it was given up.
void poll();

} // namespace camera_link
