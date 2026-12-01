// older_session, the older dialect's connection, against the fake camera (fake.h).
#include <string.h>
#include <unity.h>

#include <string>
#include <vector>

#include "camera_connection.h"
#include "device_identity.h"
#include "fake.h"
#include "gps.h"
#include "older_session.h"

using fake::Request;
using session_end::Reason;

namespace {

// A lasting connection (the link's), polled on the test clock until it ends (at most 60 s). Why it ended.
Reason runLasting(fake::Dialect dialect = fake::Dialect::Older)
{
    fake::gpsOn = true;
    fake::gpsFix = true;
    fake::camera.dialect = dialect;
    TEST_ASSERT_TRUE(older_session::start(fake::cameraIn(lumix::STATE_ON), fake::record.uuid, true));
    TEST_ASSERT_TRUE(fake::runSession(older_session::poll));
    return camera_connection::endReason();
}

// The steps of an older connection, as the card logs them.
const char *const STEP_LINES[] = {"older: connected", "older: MTU", "older: handles", "older: key read", " written",
                             "older: notification", "older: the camera knows the card", "older: the camera took"};

// What the card asked the camera after connecting.
std::vector<std::string> requestsAfterConnecting()
{
    return std::vector<std::string>(fake::requests.begin() + 1, fake::requests.end());
}

void assertRequests(const std::vector<std::string> &expected)
{
    const std::vector<std::string> asked = requestsAfterConnecting();
    std::string text;
    for (const std::string &request : asked)
        text += request + ", ";
    TEST_ASSERT_EQUAL_MESSAGE(expected.size(), asked.size(), text.c_str());
    for (size_t i = 0; i < expected.size(); i++)
        TEST_ASSERT_EQUAL_STRING_MESSAGE(expected[i].c_str(), asked[i].c_str(), text.c_str());
}

void assertWritten(uint16_t handle, const std::vector<uint8_t> &expected)
{
    const std::vector<uint8_t> data = fake::written(handle);
    TEST_ASSERT_EQUAL(expected.size(), data.size());
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected.data(), data.data(), expected.size());
}

} // namespace

// The bytes of its identity, name and time, for the key the fake camera gives (the encodings themselves:
// test/test_device_identity, test/test_lumix).
void test_older_session_writes_the_cards_identity_name_and_time()
{
    const uint8_t key[lumix::KEY_LENGTH] = {0x01, 0x02, 0x03, 0x04};
    TEST_ASSERT_EQUAL(Reason::Accepted, runLasting());
    uint8_t seed[device_identity::SEED_LENGTH];
    device_identity::cardSeed(fake::record.uuid, seed);
    uint8_t identity[device_identity::IDENTITY_LENGTH];
    device_identity::identityBytes(seed, identity);
    uint8_t field[device_identity::FIELD_LENGTH];
    device_identity::identityField(identity, key, field);
    assertWritten(fake::OLDER_DEVICE_ID, std::vector<uint8_t>(field, field + sizeof(field)));
    TEST_ASSERT_TRUE(device_identity::nameField("T1000-E", key, field));
    assertWritten(fake::OLDER_DEVICE_NAME, std::vector<uint8_t>(field, field + sizeof(field)));
    uint8_t time[lumix::TIME_LENGTH];
    int64_t utcNow = 0;
    TEST_ASSERT_TRUE(gps::utcNow(&utcNow));
    lumix::timeData(utc::fromUnixSeconds(utcNow), 0, false, time);
    assertWritten(fake::OLDER_TIME, std::vector<uint8_t>(time, time + sizeof(time)));
}

void test_older_session_with_the_clock_off_writes_no_time()
{
    fake::clockOn = false;
    TEST_ASSERT_EQUAL(Reason::Accepted, runLasting());
    TEST_ASSERT_EQUAL(0, fake::askedCount("write 004c"));
    TEST_ASSERT_TRUE(fake::linkUp());
}

void test_older_session_without_any_gps_time_ends()
{
    fake::gpsOn = true; // no fix since it was switched on
    fake::camera.dialect = fake::Dialect::Older;
    TEST_ASSERT_TRUE(older_session::start(fake::cameraIn(lumix::STATE_ON), fake::record.uuid, true));
    TEST_ASSERT_TRUE(fake::runSession(older_session::poll));
    TEST_ASSERT_EQUAL(Reason::Failed, camera_connection::endReason());
    TEST_ASSERT_EQUAL_STRING("time: no GPS time any more", camera_connection::failure());
    TEST_ASSERT_EQUAL(0, fake::askedCount("write 004c"));
}

// The key protects the identity, so the session needs it; in the clear it serves the camera's text only.
void test_older_session_needs_the_key_only_for_the_identifier()
{
    for (const fake::Dialect dialect : {fake::Dialect::Older, fake::Dialect::OlderPlain}) {
        fake::reset();
        fake::camera.refuse = {Request::Read, fake::OLDER_KEY};
        TEST_ASSERT_EQUAL(dialect == fake::Dialect::Older ? Reason::Failed : Reason::Accepted, runLasting(dialect));
    }
}

// The S5II has the identifier the key protects: its introduction stays as it is, without the requests of a camera
// that takes the identity in the clear. A lasting connection writes the time twice (the zone, as the newer dialect).
void test_older_session_introduces_the_card_with_the_key_where_the_camera_has_the_identifier()
{
    TEST_ASSERT_EQUAL(Reason::Accepted, runLasting());
    assertRequests({"mtu", "older characteristics", "read 0042", "write 0044", "write 0046", "read 0048", "read 004a",
                    "write 004c", "write 004c"});
}

// A camera without that identifier (the S5): the notifications on where the camera has a CCCD, then the
// identity and the device name in the clear, then the camera's name, the key and its text, as the older app.
// Made-up identity: test/device_identity_vectors.txt.
void test_older_session_introduces_the_card_in_the_clear_where_the_camera_has_no_identifier()
{
    TEST_ASSERT_EQUAL(Reason::Accepted, runLasting(fake::Dialect::OlderPlain));
    assertRequests({"mtu", "older characteristics", "descriptors 004f", "descriptors 0053", "write 0053",
                    "write 0056", "write 0058", "read 0048", "read 0042", "read 004a", "write 004c", "write 004c"});
    assertWritten(fake::OLDER_LOCATION_NOTIFY_CCCD, {0x01, 0x00});
    assertWritten(fake::OLDER_PLAIN_DEVICE_ID, {0x4d, 0x45, 0x49, 0x30, 0x01, 0x00, 0x10, 0x00, 0x80, 0x01, 0xa1, 0xb2,
                                                0xc3, 0xd4, 0xe5, 0xf6});
    assertWritten(fake::OLDER_PLAIN_DEVICE_NAME, {'T', '1', '0', '0', '0', '-', 'E'});
}

// As Android does for the older app: a characteristic that can be written without response is written so.
void test_older_session_writes_the_identity_without_response_where_the_camera_allows_it()
{
    fake::camera.plainWithoutResponse = true;
    TEST_ASSERT_EQUAL(Reason::Accepted, runLasting(fake::Dialect::OlderPlain));
    TEST_ASSERT_EQUAL(1, fake::askedCount("write command 0056"));
    TEST_ASSERT_EQUAL(1, fake::askedCount("write command 0058"));
    TEST_ASSERT_EQUAL(0, fake::askedCount("write 0056"));
}

void test_older_session_without_either_identifier_says_so()
{
    fake::camera.plainIdentifier = false;
    TEST_ASSERT_EQUAL(Reason::Failed, runLasting(fake::Dialect::OlderPlain));
    TEST_ASSERT_EQUAL_STRING("identifier: not on this camera", camera_connection::failure());
}

// In the clear the key only serves the camera's text, and the older app goes on without notifications on: a
// refusal of either does not end the introduction.
void test_older_session_in_the_clear_goes_on_without_the_key_or_a_cccd()
{
    fake::camera.refuse = {Request::Read, fake::OLDER_KEY};
    TEST_ASSERT_EQUAL(Reason::Accepted, runLasting(fake::Dialect::OlderPlain));
    fake::reset();
    fake::camera.refuse = {Request::Write, fake::OLDER_LOCATION_NOTIFY_CCCD};
    TEST_ASSERT_EQUAL(Reason::Accepted, runLasting(fake::Dialect::OlderPlain));
}

void test_older_session_takes_01_after_the_device_name()
{
    TEST_ASSERT_EQUAL(Reason::Accepted, runLasting());
    TEST_ASSERT_TRUE(fake::logged("older: the camera knows the card (01 on the location notify)"));
}

void test_older_session_takes_01_that_comes_before_the_device_name()
{
    fake::camera.knownAfter = fake::OLDER_DEVICE_ID;
    TEST_ASSERT_EQUAL(Reason::Accepted, runLasting());
    TEST_ASSERT_EQUAL(1, fake::askedCount("write 0046")); // the device name is still written
}

void test_older_session_takes_01_on_the_time_notify()
{
    fake::camera.knownOn = fake::OLDER_TIME_NOTIFY;
    TEST_ASSERT_EQUAL(Reason::Accepted, runLasting());
    TEST_ASSERT_TRUE(fake::logged("older: the camera knows the card (01 on the time notify)"));
}

void test_older_session_without_01_is_a_card_not_taken_after_15_s()
{
    fake::camera.knowsCard = false;
    TEST_ASSERT_EQUAL(Reason::NotTaken, runLasting());
    TEST_ASSERT_EQUAL_STRING("no 01 from the camera in 15 s", camera_connection::failure());
    TEST_ASSERT_FALSE(fake::linkUp());
}

// A lasting connection: once the camera takes the card, the open connection is the caller's (link_control
// sends the locations); the session sends none and its cancel() leaves it open.
void test_older_session_hands_a_lasting_connection_over()
{
    TEST_ASSERT_EQUAL(Reason::Accepted, runLasting());
    TEST_ASSERT_EQUAL_HEX16(fake::OLDER_LOCATION, older_session::locationHandle());
    TEST_ASSERT_EQUAL_HEX16(fake::OLDER_LOCATION_NOTIFY, older_session::locationNotifyHandle());
    fake::advance(30000);
    TEST_ASSERT_FALSE(older_session::poll()); // idle
    TEST_ASSERT_EQUAL(0, fake::askedCount("write 0050"));
    older_session::cancel();
    TEST_ASSERT_TRUE(fake::linkUp());
}

// The lines of 'log' are for the events of a walk and a whole older pairing (log.h): the steps of a
// lasting connection are only sent, a pairing's are kept.
void test_older_session_only_sends_the_steps_of_a_lasting_connection()
{
    TEST_ASSERT_EQUAL(Reason::Accepted, runLasting());
    for (const char *step : STEP_LINES) {
        TEST_ASSERT_TRUE_MESSAGE(fake::logged(step), step);
        TEST_ASSERT_FALSE_MESSAGE(fake::kept(step), step);
    }
}

void test_older_session_lists_no_gatt_in_a_lasting_connection()
{
    TEST_ASSERT_EQUAL(Reason::Accepted, runLasting(fake::Dialect::OlderPlain));
    TEST_ASSERT_FALSE(fake::logged("gatt:"));
    TEST_ASSERT_EQUAL(0, fake::askedCount("attributes 0001"));
}

void test_older_session_keeps_the_steps_of_a_pairing()
{
    fake::gpsOn = true;
    fake::gpsFix = true;
    fake::camera.dialect = fake::Dialect::Older;
    TEST_ASSERT_TRUE(older_session::start(fake::cameraIn(lumix::STATE_PAIRING), fake::record.uuid, false));
    TEST_ASSERT_TRUE(fake::runSession(older_session::poll));
    TEST_ASSERT_EQUAL(Reason::Accepted, camera_connection::endReason());
    for (const char *step : STEP_LINES)
        TEST_ASSERT_TRUE_MESSAGE(fake::kept(step), step);
}

void runOlderSessionTests()
{
    RUN_TEST(test_older_session_writes_the_cards_identity_name_and_time);
    RUN_TEST(test_older_session_with_the_clock_off_writes_no_time);
    RUN_TEST(test_older_session_without_any_gps_time_ends);
    RUN_TEST(test_older_session_needs_the_key_only_for_the_identifier);
    RUN_TEST(test_older_session_takes_01_after_the_device_name);
    RUN_TEST(test_older_session_takes_01_that_comes_before_the_device_name);
    RUN_TEST(test_older_session_takes_01_on_the_time_notify);
    RUN_TEST(test_older_session_without_01_is_a_card_not_taken_after_15_s);
    RUN_TEST(test_older_session_hands_a_lasting_connection_over);
    RUN_TEST(test_older_session_only_sends_the_steps_of_a_lasting_connection);
    RUN_TEST(test_older_session_keeps_the_steps_of_a_pairing);
    RUN_TEST(test_older_session_lists_no_gatt_in_a_lasting_connection);
    RUN_TEST(test_older_session_introduces_the_card_with_the_key_where_the_camera_has_the_identifier);
    RUN_TEST(test_older_session_introduces_the_card_in_the_clear_where_the_camera_has_no_identifier);
    RUN_TEST(test_older_session_writes_the_identity_without_response_where_the_camera_allows_it);
    RUN_TEST(test_older_session_without_either_identifier_says_so);
    RUN_TEST(test_older_session_in_the_clear_goes_on_without_the_key_or_a_cccd);
}
