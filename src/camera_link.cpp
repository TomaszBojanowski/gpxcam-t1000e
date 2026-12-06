#include "camera_link.h"

#include <Arduino.h>
#include <bluefruit.h>
#include <stdio.h>
#include <string.h>

#include "log.h"
#include "lumix.h"

// Sources: S140 7.3.0 API (ble.h, ble_gap.h, ble_gattc.h), Bluefruit52Lib 0.21.0
// (BLECentral.cpp: connect() uses the scanner's parameters and the central link
// configuration set in Bluefruit.begin(); it cannot set the supervision timeout, so the
// card connects with sd_ble_gap_connect() itself, listening all the time while it connects).

namespace {

constexpr UBaseType_t QUEUE_LENGTH = 6; // one request at a time: its answer, notifications, a disconnect
StaticQueue_t queueControl;
uint8_t queueStorage[QUEUE_LENGTH * sizeof(camera_link::Event)];
QueueHandle_t eventQueue = nullptr;

volatile uint16_t connHandle = BLE_CONN_HANDLE_INVALID; // written by the BLE task
volatile uint32_t lost = 0;

// Whether a connection is wanted: set by connect(), cleared by close() (loop task). A connection can come
// up just as the loop task gives it up: sd_ble_gap_connect_cancel() then fails ("connection completed
// occurred", ble_gap.h) and the Connected event is still on its way, so a session that ends sees no
// connection and closes none. The BLE task closes such a connection at once instead of handing it to
// nobody (it would stay open, the camera showing a connection without locations).
volatile bool connectionWanted = false;
volatile uint32_t unwantedClosed = 0; // written by the BLE task
uint32_t unwantedLogged = 0;          // loop task

// The connection as Android 15 (gpxcam app) sets it up with the S5II, read from the phone's
// HCI log (docs/PROTOCOL.md): interval 48.75 ms, latency 0, supervision timeout 5 s, and
// packets of 61 bytes (the camera's MTU 57 plus the 4-byte L2CAP header). With Bluefruit's
// defaults (20 ms, 2 s, 27-byte packets) the camera's Bluetooth dropped or hung after hours.
constexpr uint16_t CONN_INTERVAL = 39;        // in 1.25 ms: 48.75 ms
constexpr uint16_t SLAVE_LATENCY = 0;
constexpr uint16_t SUPERVISION_TIMEOUT = 500; // in 10 ms: 5 s
constexpr uint16_t DATA_LENGTH = 61;          // bytes per packet, both ways

// While connecting, the radio listens all the time (window = interval) instead of the scanner's
// 50 ms of every 100 ms, so it does not miss half of the camera's advertisements; it lasts at most
// CONNECT_TIMEOUT_MS. Units of ble_gap_scan_params_t (ble_gap.h): 0.625 ms; a window may equal the
// interval. The other fields are the scanner's (Bluefruit BLEScanner: legacy, 1 Mb/s, accept all).
constexpr uint16_t INITIATOR_INTERVAL = 80; // 50 ms
constexpr uint16_t INITIATOR_WINDOW = INITIATOR_INTERVAL;

// Connection parameters travel from the BLE task to poll() through their own queue, so the
// GATT steps of newer_session and link_control never see them.
enum class ParamsEvent : uint8_t {
    Connected,     // the parameters the connection started with
    CameraRequest, // the camera asked for others (Bluefruit accepts them, BLECentral.cpp)
    Changed,
};

struct ParamsInfo {
    ParamsEvent type;
    ble_gap_conn_params_t params;
};

constexpr UBaseType_t PARAMS_QUEUE_LENGTH = 4;
StaticQueue_t paramsQueueControl;
uint8_t paramsQueueStorage[PARAMS_QUEUE_LENGTH * sizeof(ParamsInfo)];
QueueHandle_t paramsQueue = nullptr;

// Units of ble_gap_conn_params_t (ble_gap.h): the interval in 1.25 ms, the timeout in 10 ms.
constexpr uint32_t INTERVAL_UNIT_US = 1250;
constexpr uint32_t TIMEOUT_UNIT_MS = 10;
constexpr size_t PARAMS_TEXT_MAX = 100;

constexpr uint16_t FIRST_HANDLE = 0x0001;

// Vendor-specific UUIDs: the SoftDevice keeps the 128-bit base and gives it a type; the
// UUID is then (type, bytes 12-13 of the little-endian form) (ble.h, sd_ble_uuid_vs_add()).
ble_uuid_t serviceUuid = {};
ble_uuid_t characteristicUuids[camera_link::NEWER_CHARACTERISTIC_COUNT] = {};

const uint8_t *const CHARACTERISTIC_UUIDS[camera_link::NEWER_CHARACTERISTIC_COUNT] = {
    lumix::KEY_UUID,  lumix::DEVICE_ID_UUID,  lumix::APP_NAME_UUID,  lumix::DEVICE_NAME_UUID,
    lumix::TIME_UUID, lumix::GPS_MODE_UUID, lumix::GPS_NOTIFY_UUID, lumix::LOCATION_UUID};

// The older dialect's characteristics, registered so the card can speak it too (no service UUID:
// found by reading across the handle range, older_session.cpp).
ble_uuid_t olderCharacteristicUuids[lumix::OLDER_CHARACTERISTIC_COUNT] = {};
const uint8_t *const OLDER_CHARACTERISTIC_UUIDS[lumix::OLDER_CHARACTERISTIC_COUNT] = {
    lumix::OLDER_KEY_UUID,         lumix::OLDER_DEVICE_ID_UUID,   lumix::OLDER_DEVICE_NAME_UUID,
    lumix::OLDER_CAMERA_NAME_UUID, lumix::OLDER_CAMERA_TEXT_UUID, lumix::OLDER_TIME_UUID,
    lumix::OLDER_TIME_NOTIFY_UUID, lumix::OLDER_LOCATION_UUID,    lumix::OLDER_LOCATION_NOTIFY_UUID,
    lumix::OLDER_PLAIN_DEVICE_ID_UUID, lumix::OLDER_PLAIN_DEVICE_NAME_UUID};

uint8_t registeredCount = 0; // vendor UUIDs begin() registered
static_assert(camera_link::OLDER_CHARACTERISTIC_COUNT == lumix::OLDER_CHARACTERISTIC_COUNT,
              "the older-characteristic enum and UUID list agree");

// Which list the characteristics of the next discovery are matched against: set by the find...
// functions, newer by connect() (loop task), read by the BLE task when the discovery answers come.
enum class Discovery : uint8_t { Newer, Older, NewerShutter, OlderShutter };
volatile Discovery discovery = Discovery::Newer;

// The older shutter's service and characteristics: their 128-bit UUIDs share a base (bytes 0..1 and
// 4..15 as written), so the SoftDevice keeps one entry for all three. The newer one's are in the newer service.
ble_uuid_t shutterServiceUuid = {};
ble_uuid_t shutterCharacteristicUuids[camera_link::SHUTTER_CHARACTERISTIC_COUNT] = {};
ble_uuid_t newerShutterCharacteristicUuids[camera_link::SHUTTER_CHARACTERISTIC_COUNT] = {};
const uint8_t *const NEWER_SHUTTER_CHARACTERISTIC_UUIDS[camera_link::SHUTTER_CHARACTERISTIC_COUNT] = {
    lumix::NEWER_SHUTTER_COMMAND_UUID, lumix::NEWER_SHUTTER_ANSWER_UUID};
const uint8_t *const SHUTTER_CHARACTERISTIC_UUIDS[camera_link::SHUTTER_CHARACTERISTIC_COUNT] = {
    lumix::SHUTTER_COMMAND_UUID, lumix::SHUTTER_ANSWER_UUID};

constexpr bool sameBase(const uint8_t (&a)[lumix::UUID_LENGTH], const uint8_t (&b)[lumix::UUID_LENGTH])
{
    for (size_t i = 0; i < lumix::UUID_LENGTH; i++)
        if (i != 2 && i != 3 && a[i] != b[i]) // bytes 2..3 are the 16-bit part (octets 13 and 12, ble.h)
            return false;
    return true;
}
static_assert(sameBase(lumix::SHUTTER_SERVICE_UUID, lumix::SHUTTER_COMMAND_UUID) &&
                  sameBase(lumix::SHUTTER_SERVICE_UUID, lumix::SHUTTER_ANSWER_UUID),
              "one vendor UUID for the shutter");

bool registerUuid(const uint8_t bigEndian[lumix::UUID_LENGTH], ble_uuid_t *out)
{
    ble_uuid128_t base;
    for (size_t i = 0; i < lumix::UUID_LENGTH; i++)
        base.uuid128[i] = bigEndian[lumix::UUID_LENGTH - 1 - i];
    uint8_t type = 0;
    if (sd_ble_uuid_vs_add(&base, &type) != NRF_SUCCESS)
        return false;
    out->type = type;
    out->uuid = (uint16_t)(base.uuid128[13] << 8 | base.uuid128[12]);
    return true;
}

void queueEvent(const camera_link::Event &event)
{
    if (xQueueSend(eventQueue, &event, 0) != pdTRUE)
        lost++;
}

uint8_t propertiesOf(const ble_gatt_char_props_t &properties)
{
    return (properties.read ? camera_link::PROPERTY_READ : 0) | (properties.write ? camera_link::PROPERTY_WRITE : 0) |
           (properties.notify ? camera_link::PROPERTY_NOTIFY : 0) |
           (properties.indicate ? camera_link::PROPERTY_INDICATE : 0) |
           (properties.write_wo_resp ? camera_link::PROPERTY_WRITE_NO_RESPONSE : 0);
}

void addCharacteristics(const ble_gattc_evt_char_disc_rsp_t &response, camera_link::Event *out)
{
    for (uint16_t i = 0; i < response.count; i++) {
        const ble_gattc_char_t &found = response.chars[i];
        out->characteristics.lastHandle = found.handle_value;
        if (discovery == Discovery::NewerShutter || discovery == Discovery::OlderShutter) {
            const ble_uuid_t *const wantedUuids =
                discovery == Discovery::OlderShutter ? shutterCharacteristicUuids : newerShutterCharacteristicUuids;
            for (uint8_t which = 0; which < camera_link::SHUTTER_CHARACTERISTIC_COUNT; which++) {
                const ble_uuid_t &wanted = wantedUuids[which];
                if (found.uuid.type != wanted.type || found.uuid.uuid != wanted.uuid ||
                    out->characteristics.shutterCount >= camera_link::SHUTTER_CHARACTERISTIC_COUNT)
                    continue;
                camera_link::FoundShutterCharacteristic &entry =
                    out->characteristics.shutterList[out->characteristics.shutterCount++];
                entry.which = (camera_link::ShutterCharacteristic)which;
                entry.properties = propertiesOf(found.char_props);
                entry.valueHandle = found.handle_value;
            }
            continue; // the shutter: nothing of the dialects here
        }
        if (discovery == Discovery::Older) {
            for (uint8_t which = 0; which < camera_link::OLDER_CHARACTERISTIC_COUNT; which++) {
                const ble_uuid_t &wanted = olderCharacteristicUuids[which];
                if (found.uuid.type != wanted.type || found.uuid.uuid != wanted.uuid ||
                    out->characteristics.olderCount >= camera_link::OLDER_CHARACTERISTIC_COUNT)
                    continue;
                camera_link::FoundOlderCharacteristic &entry =
                    out->characteristics.olderList[out->characteristics.olderCount++];
                entry.which = (camera_link::OlderCharacteristic)which;
                entry.properties = propertiesOf(found.char_props);
                entry.valueHandle = found.handle_value;
            }
            continue; // older: do not also match the newer list
        }
        for (uint8_t which = 0; which < camera_link::NEWER_CHARACTERISTIC_COUNT; which++) {
            const ble_uuid_t &wanted = characteristicUuids[which];
            if (found.uuid.type != wanted.type || found.uuid.uuid != wanted.uuid ||
                out->characteristics.count >= camera_link::NEWER_CHARACTERISTIC_COUNT)
                continue;
            camera_link::FoundNewerCharacteristic &entry = out->characteristics.list[out->characteristics.count++];
            entry.which = (camera_link::NewerCharacteristic)which;
            entry.properties = propertiesOf(found.char_props);
            entry.valueHandle = found.handle_value;
        }
    }
}

// Descriptors follow the value of their characteristic until the next characteristic
// declaration (Bluetooth Core Vol 3, Part G, 3.3).
void addDescriptors(const ble_gattc_evt_desc_disc_rsp_t &response, camera_link::Event *out)
{
    for (uint16_t i = 0; i < response.count; i++) {
        const ble_gattc_desc_t &found = response.descs[i];
        out->descriptors.lastHandle = found.handle;
        if (found.uuid.type != BLE_UUID_TYPE_BLE)
            continue;
        if (found.uuid.uuid == BLE_UUID_CHARACTERISTIC) {
            out->descriptors.nextCharacteristic = true;
            return;
        }
        if (found.uuid.uuid == BLE_UUID_DESCRIPTOR_CLIENT_CHAR_CONFIG && out->descriptors.cccdHandle == 0)
            out->descriptors.cccdHandle = found.handle;
    }
}

// Keeps the declarations and CCCDs among the attributes of one answer, which has either 16-bit or 128-bit
// types (the 128-bit ones are values of vendor characteristics, none kept).
void addAttributes(const ble_gattc_evt_attr_info_disc_rsp_t &response, camera_link::Event *out)
{
    for (uint16_t i = 0; i < response.count; i++) {
        if (response.format != BLE_GATTC_ATTR_INFO_FORMAT_16BIT) {
            out->attributes.lastHandle = response.info.attr_info128[i].handle;
            continue;
        }
        const ble_gattc_attr_info16_t &found = response.info.attr_info16[i];
        camera_link::AttributeKind kind;
        if (found.uuid.uuid == BLE_UUID_SERVICE_PRIMARY || found.uuid.uuid == BLE_UUID_SERVICE_SECONDARY)
            kind = camera_link::AttributeKind::Service;
        else if (found.uuid.uuid == BLE_UUID_CHARACTERISTIC)
            kind = camera_link::AttributeKind::Characteristic;
        else if (found.uuid.uuid == BLE_UUID_DESCRIPTOR_CLIENT_CHAR_CONFIG)
            kind = camera_link::AttributeKind::Cccd;
        else {
            out->attributes.lastHandle = found.handle;
            continue;
        }
        if (out->attributes.count >= camera_link::MAX_ATTRIBUTES)
            return; // the next search starts after the last kept one
        out->attributes.list[out->attributes.count++] = {found.handle, kind};
        out->attributes.lastHandle = found.handle;
    }
}

void queueParams(ParamsEvent type, const ble_gap_conn_params_t &params)
{
    const ParamsInfo info = {type, params};
    if (xQueueSend(paramsQueue, &info, 0) != pdTRUE)
        lost++;
}

// "interval 48.75 ms, latency 0, supervision timeout 5000 ms"; an interval range when the
// minimum and maximum differ (a camera request). The longest, with every field at its largest
// (uint16_t), is about 90 characters.
void formatParams(const ble_gap_conn_params_t &params, char (&out)[PARAMS_TEXT_MAX])
{
    const uint32_t minUs = params.min_conn_interval * INTERVAL_UNIT_US;
    const uint32_t maxUs = params.max_conn_interval * INTERVAL_UNIT_US;
    char range[16] = ""; // "-81918.75"
    if (maxUs != minUs)
        snprintf(range, sizeof(range), "-%lu.%02lu", (unsigned long)(maxUs / 1000) % 100000,
                 (unsigned long)(maxUs % 1000 / 10));
    snprintf(out, sizeof(out), "interval %lu.%02lu%s ms, latency %u, supervision timeout %lu ms",
             (unsigned long)(minUs / 1000) % 100000, (unsigned long)(minUs % 1000 / 10), range,
             params.slave_latency, (unsigned long)(params.conn_sup_timeout * TIMEOUT_UNIT_MS));
}

} // namespace

namespace camera_link {

bool begin()
{
    eventQueue = xQueueCreateStatic(QUEUE_LENGTH, sizeof(Event), queueStorage, &queueControl);
    paramsQueue = xQueueCreateStatic(PARAMS_QUEUE_LENGTH, sizeof(ParamsInfo), paramsQueueStorage, &paramsQueueControl);
    registeredCount = 0;
    if (!registerUuid(lumix::SERVICE_UUID, &serviceUuid))
        return false;
    registeredCount++;
    for (size_t i = 0; i < NEWER_CHARACTERISTIC_COUNT; i++) {
        if (!registerUuid(CHARACTERISTIC_UUIDS[i], &characteristicUuids[i]))
            return false;
        registeredCount++;
    }
    for (size_t i = 0; i < lumix::OLDER_CHARACTERISTIC_COUNT; i++) {
        if (!registerUuid(OLDER_CHARACTERISTIC_UUIDS[i], &olderCharacteristicUuids[i]))
            return false;
        registeredCount++;
    }
    if (!registerUuid(lumix::SHUTTER_SERVICE_UUID, &shutterServiceUuid))
        return false;
    registeredCount++;
    for (size_t i = 0; i < SHUTTER_CHARACTERISTIC_COUNT; i++) {
        // the same base: only its 16-bit part differs (sameBase() above)
        const uint8_t *uuid = SHUTTER_CHARACTERISTIC_UUIDS[i];
        shutterCharacteristicUuids[i] = {(uint16_t)(uuid[2] << 8 | uuid[3]), shutterServiceUuid.type};
    }
    for (size_t i = 0; i < SHUTTER_CHARACTERISTIC_COUNT; i++) {
        if (!registerUuid(NEWER_SHUTTER_CHARACTERISTIC_UUIDS[i], &newerShutterCharacteristicUuids[i]))
            return false;
        registeredCount++;
    }
    return true;
}

uint8_t registeredUuidCount()
{
    return registeredCount;
}

void onBleEvent(const ble_evt_t *event)
{
    if (eventQueue == nullptr)
        return;
    const uint16_t id = event->header.evt_id;
    const uint16_t eventConn = event->evt.common_evt.conn_handle; // same offset for all events
    Event out = {};
    if (id == BLE_GAP_EVT_CONNECTED) {
        if (event->evt.gap_evt.params.connected.role != BLE_GAP_ROLE_CENTRAL)
            return;
        if (!connectionWanted) { // given up meanwhile: closed, and its Disconnected is not for us
            sd_ble_gap_disconnect(eventConn, BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
            unwantedClosed++;
            return;
        }
        connHandle = eventConn;
        out.type = EventType::Connected;
        queueEvent(out);
        queueParams(ParamsEvent::Connected, event->evt.gap_evt.params.connected.conn_params);
        // Longer packets, as the phone asks for them; the times are left to the SoftDevice
        // (ble_gap.h, BLE_GAP_DATA_LENGTH_AUTO). If it refuses, the link works with 27 bytes.
        const ble_gap_data_length_params_t dataLength = {DATA_LENGTH, DATA_LENGTH, BLE_GAP_DATA_LENGTH_AUTO,
                                                         BLE_GAP_DATA_LENGTH_AUTO};
        sd_ble_gap_data_length_update(eventConn, &dataLength, nullptr);
        return;
    }
    if (connHandle == BLE_CONN_HANDLE_INVALID || eventConn != connHandle)
        return;
    const ble_gattc_evt_t &gattc = event->evt.gattc_evt;
    switch (id) {
    case BLE_GAP_EVT_DISCONNECTED:
        connHandle = BLE_CONN_HANDLE_INVALID;
        out.type = EventType::Disconnected;
        out.status = event->evt.gap_evt.params.disconnected.reason;
        queueEvent(out);
        return;
    case BLE_GAP_EVT_SEC_REQUEST:
        out.type = EventType::SecurityRequest;
        queueEvent(out);
        return;
    case BLE_GAP_EVT_CONN_PARAM_UPDATE_REQUEST:
        queueParams(ParamsEvent::CameraRequest, event->evt.gap_evt.params.conn_param_update_request.conn_params);
        return;
    case BLE_GAP_EVT_CONN_PARAM_UPDATE:
        queueParams(ParamsEvent::Changed, event->evt.gap_evt.params.conn_param_update.conn_params);
        return;
    default:
        break;
    }
    out.status = gattc.gatt_status; // the GATT client events below
    switch (id) {
    case BLE_GATTC_EVT_EXCHANGE_MTU_RSP:
        out.type = EventType::MtuExchanged;
        out.mtu = gattc.params.exchange_mtu_rsp.server_rx_mtu;
        break;
    case BLE_GATTC_EVT_PRIM_SRVC_DISC_RSP:
        out.type = EventType::ServiceFound;
        if (gattc.gatt_status == BLE_GATT_STATUS_SUCCESS && gattc.params.prim_srvc_disc_rsp.count > 0) {
            out.service.found = true;
            out.service.startHandle = gattc.params.prim_srvc_disc_rsp.services[0].handle_range.start_handle;
            out.service.endHandle = gattc.params.prim_srvc_disc_rsp.services[0].handle_range.end_handle;
        }
        break;
    case BLE_GATTC_EVT_CHAR_DISC_RSP:
        out.type = EventType::CharacteristicsFound;
        if (gattc.gatt_status == BLE_GATT_STATUS_SUCCESS)
            addCharacteristics(gattc.params.char_disc_rsp, &out);
        break;
    case BLE_GATTC_EVT_DESC_DISC_RSP:
        out.type = EventType::DescriptorsFound;
        if (gattc.gatt_status == BLE_GATT_STATUS_SUCCESS)
            addDescriptors(gattc.params.desc_disc_rsp, &out);
        break;
    case BLE_GATTC_EVT_ATTR_INFO_DISC_RSP:
        out.type = EventType::AttributesFound;
        if (gattc.gatt_status == BLE_GATT_STATUS_SUCCESS)
            addAttributes(gattc.params.attr_info_disc_rsp, &out);
        break;
    case BLE_GATTC_EVT_HVX:
        // An indication must be confirmed before the camera can send the next one.
        if (gattc.params.hvx.type == BLE_GATT_HVX_INDICATION)
            sd_ble_gattc_hv_confirm(connHandle, gattc.params.hvx.handle);
        out.type = EventType::Notified;
        out.read.handle = gattc.params.hvx.handle;
        out.read.length = (uint8_t)min((uint16_t)MAX_READ_LENGTH, gattc.params.hvx.len);
        memcpy(out.read.data, gattc.params.hvx.data, out.read.length);
        break;
    case BLE_GATTC_EVT_READ_RSP:
        out.type = EventType::ReadDone;
        out.read.handle = gattc.params.read_rsp.handle;
        out.read.length = (uint8_t)min((uint16_t)MAX_READ_LENGTH, gattc.params.read_rsp.len);
        memcpy(out.read.data, gattc.params.read_rsp.data, out.read.length);
        break;
    case BLE_GATTC_EVT_WRITE_RSP:
        out.type = EventType::WriteDone;
        break;
    case BLE_GATTC_EVT_WRITE_CMD_TX_COMPLETE: // a write command is sent; no answer follows (camera_link.h)
        out.type = EventType::WriteDone;
        break;
    case BLE_GATTC_EVT_TIMEOUT:
        out.type = EventType::GattTimeout;
        break;
    default:
        return;
    }
    queueEvent(out);
}

bool nextEvent(Event *event)
{
    return eventQueue != nullptr && xQueueReceive(eventQueue, event, 0) == pdTRUE;
}

bool connect(const camera_list::Report &camera)
{
    if (connHandle != BLE_CONN_HANDLE_INVALID)
        return false;
    discovery = Discovery::Newer; // a new connection discovers the newer dialect unless asked otherwise
    xQueueReset(eventQueue); // answers from an earlier connection
    ble_gap_addr_t address = {};
    address.addr_type = camera.addressType;
    memcpy(address.addr, camera.address, camera_list::ADDRESS_LENGTH);
    const ble_gap_conn_params_t params = {CONN_INTERVAL, CONN_INTERVAL, SLAVE_LATENCY, SUPERVISION_TIMEOUT};
    ble_gap_scan_params_t initiator = *Bluefruit.Scanner.getParams();
    initiator.interval = INITIATOR_INTERVAL;
    initiator.window = INITIATOR_WINDOW;
    initiator.timeout = BLE_GAP_SCAN_TIMEOUT_UNLIMITED; // the sessions cancel after CONNECT_TIMEOUT_MS
    connectionWanted = true; // before: the Connected event may come at once
    if (sd_ble_gap_connect(&address, &initiator, &params, CONN_CFG_CENTRAL) == NRF_SUCCESS)
        return true;
    connectionWanted = false;
    return false;
}

bool connected()
{
    return connHandle != BLE_CONN_HANDLE_INVALID;
}

bool exchangeMtu(uint16_t mtu)
{
    return sd_ble_gattc_exchange_mtu_request(connHandle, mtu) == NRF_SUCCESS;
}

bool findService()
{
    return sd_ble_gattc_primary_services_discover(connHandle, FIRST_HANDLE, &serviceUuid) == NRF_SUCCESS;
}

bool findNewerCharacteristics(uint16_t startHandle, uint16_t endHandle)
{
    discovery = Discovery::Newer;
    const ble_gattc_handle_range_t range = {startHandle, endHandle};
    return sd_ble_gattc_characteristics_discover(connHandle, &range) == NRF_SUCCESS;
}

bool findShutterService(ShutterPlace place)
{
    const ble_uuid_t *const uuid = place == ShutterPlace::Newer ? &serviceUuid : &shutterServiceUuid;
    return sd_ble_gattc_primary_services_discover(connHandle, FIRST_HANDLE, uuid) == NRF_SUCCESS;
}

bool findShutterCharacteristics(ShutterPlace place, uint16_t startHandle, uint16_t endHandle)
{
    discovery = place == ShutterPlace::Newer ? Discovery::NewerShutter : Discovery::OlderShutter;
    const ble_gattc_handle_range_t range = {startHandle, endHandle};
    return sd_ble_gattc_characteristics_discover(connHandle, &range) == NRF_SUCCESS;
}

bool findOlderCharacteristics(uint16_t startHandle, uint16_t endHandle)
{
    discovery = Discovery::Older;
    const ble_gattc_handle_range_t range = {startHandle, endHandle};
    return sd_ble_gattc_characteristics_discover(connHandle, &range) == NRF_SUCCESS;
}

bool findDescriptors(uint16_t startHandle, uint16_t endHandle)
{
    const ble_gattc_handle_range_t range = {startHandle, endHandle};
    return sd_ble_gattc_descriptors_discover(connHandle, &range) == NRF_SUCCESS;
}

bool findAttributes(uint16_t startHandle, uint16_t endHandle)
{
    const ble_gattc_handle_range_t range = {startHandle, endHandle};
    return sd_ble_gattc_attr_info_discover(connHandle, &range) == NRF_SUCCESS;
}

bool read(uint16_t handle)
{
    return sd_ble_gattc_read(connHandle, handle, 0) == NRF_SUCCESS;
}

bool write(uint16_t handle, const uint8_t *data, uint16_t length, bool withResponse)
{
    ble_gattc_write_params_t params = {};
    params.write_op = withResponse ? BLE_GATT_OP_WRITE_REQ : BLE_GATT_OP_WRITE_CMD;
    params.flags = 0;
    params.handle = handle;
    params.offset = 0;
    params.len = length;
    params.p_value = data;
    return sd_ble_gattc_write(connHandle, &params) == NRF_SUCCESS;
}

bool close()
{
    connectionWanted = false;    // first: a connection that completes now is closed by onBleEvent()
    sd_ble_gap_connect_cancel(); // NRF_ERROR_INVALID_STATE when no connection is being made
    if (!connected())
        return false;
    return sd_ble_gap_disconnect(connHandle, BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION) == NRF_SUCCESS;
}

uint32_t lostEvents()
{
    return lost;
}

void poll()
{
    if (paramsQueue == nullptr)
        return;
    const uint32_t closed = unwantedClosed;
    if (closed != unwantedLogged) {
        unwantedLogged = closed;
        logger::line("camera: a connection that came up after it was given up was closed (%lu since start)",
                     (unsigned long)closed);
    }
    ParamsInfo info;
    char text[PARAMS_TEXT_MAX];
    while (xQueueReceive(paramsQueue, &info, 0) == pdTRUE) {
        formatParams(info.params, text);
        switch (info.type) {
        case ParamsEvent::Connected: // every connection's, the same each time: not for the history
            logger::transient("camera: connection %s", text);
            break;
        case ParamsEvent::CameraRequest:
            logger::line("camera: asks for %s", text);
            break;
        case ParamsEvent::Changed:
            logger::line("camera: connection changed to %s", text);
            break;
        }
    }
}

} // namespace camera_link
