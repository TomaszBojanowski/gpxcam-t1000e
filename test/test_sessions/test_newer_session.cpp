// newer_session, the newer dialect's introduction, against the fake camera (fake.h).
#include <stdio.h>
#include <string.h>
#include <unity.h>

#include <ble_hci.h>

#include "camera_connection.h"
#include "fake.h"
#include "gps.h"
#include "newer_session.h"

using fake::Request;
using session_end::Reason;

namespace {

bool startSession(bool keepOpen)
{
    fake::gpsOn = true;
    fake::gpsFix = true;
    return newer_session::start(fake::cameraIn(keepOpen ? lumix::STATE_ON : lumix::STATE_PAIRING), fake::record.uuid,
                                 keepOpen);
}

// Polls the session until it ends; *tookMs: how long it ran. Why it ended.
Reason run(uint32_t *tookMs = nullptr)
{
    TEST_ASSERT_TRUE(fake::runSession(newer_session::poll, tookMs));
    return camera_connection::endReason();
}

// The time limit of a step after connecting (camera_link.h).
uint32_t limitOf(const fake::Step &step)
{
    return step.request == Request::Mtu ? camera_link::MTU_TIMEOUT_MS : camera_link::REQUEST_TIMEOUT_MS;
}

} // namespace

void test_session_introduces_the_card_and_closes_the_connection()
{
    TEST_ASSERT_TRUE(startSession(false));
    TEST_ASSERT_EQUAL(Reason::Accepted, run());
    TEST_ASSERT_EQUAL(1, fake::askedCount("write 001a")); // the time, once when pairing
    TEST_ASSERT_EQUAL(1, fake::askedCount("close"));
    TEST_ASSERT_FALSE(fake::linkUp());
}

// A camera that sends its characteristics three in an answer, each 1.3 s after its request: each answer comes
// within its time limit, the search as a whole takes longer than one.
void test_session_gives_each_answer_of_the_characteristic_search_its_own_time_limit()
{
    fake::camera.characteristicsInParts = true;
    fake::answerMs = 1300;
    TEST_ASSERT_TRUE(startSession(false));
    TEST_ASSERT_EQUAL(Reason::Accepted, run());
    TEST_ASSERT_GREATER_THAN(camera_link::REQUEST_TIMEOUT_MS, fake::askedCount("characteristics") * fake::answerMs);
}

// The bytes of each write, for the key the fake camera gives (the encodings themselves: test/test_lumix).
void test_session_writes_the_cards_identity_names_and_time()
{
    const uint8_t key[lumix::KEY_LENGTH] = {0x01, 0x02, 0x03, 0x04};
    // At a whole second of the fake clock: the session (tens of ms) ends within it, so the time read after it is
    // the one written, whatever time the earlier tests left on the clock.
    fake::advance(1000 - fake::now() % 1000);
    TEST_ASSERT_TRUE(startSession(false));
    TEST_ASSERT_EQUAL(Reason::Accepted, run());
    uint8_t id[lumix::DEVICE_ID_LENGTH];
    lumix::deviceIdPlain(fake::record.uuid, id);
    lumix::applyKey(id, sizeof(id), key);
    TEST_ASSERT_TRUE(fake::written(fake::DEVICE_ID) == std::vector<uint8_t>(id, id + sizeof(id)));
    uint8_t name[lumix::DEVICE_NAME_MAX_LENGTH];
    const size_t length = lumix::deviceNamePlain("T1000-E", name);
    lumix::applyKey(name, length, key);
    TEST_ASSERT_TRUE(fake::written(fake::DEVICE_NAME) == std::vector<uint8_t>(name, name + length));
    const std::vector<uint8_t> app = fake::written(fake::APP_NAME);
    TEST_ASSERT_EQUAL(lumix::APP_NAME_LENGTH, app.size());
    TEST_ASSERT_EQUAL_STRING_LEN("gpxcam T1000-E ", (const char *)app.data(), 15);
    uint8_t time[lumix::TIME_LENGTH];
    int64_t utcNow = 0;
    TEST_ASSERT_TRUE(gps::utcNow(&utcNow));
    lumix::timeData(utc::fromUnixSeconds(utcNow), 0, false, time);
    TEST_ASSERT_TRUE(fake::written(fake::TIME) == std::vector<uint8_t>(time, time + sizeof(time)));
}

// The app name needs an MTU of 35; a smaller one ends the session before anything is written.
void test_session_needs_an_mtu_for_its_longest_write()
{
    fake::camera.mtu = 34;
    TEST_ASSERT_TRUE(startSession(false));
    TEST_ASSERT_EQUAL(Reason::Failed, run());
    TEST_ASSERT_EQUAL_STRING("MTU: 34, writes of 32 bytes need 35", camera_connection::failure());
    fake::reset();
    fake::camera.mtu = 35;
    TEST_ASSERT_TRUE(startSession(false));
    TEST_ASSERT_EQUAL(Reason::Accepted, run());
}

// The second time write only makes the zone count: what keeps it from being sent does not end the connection.
void test_session_goes_on_without_the_second_time()
{
    fake::camera.deny = {Request::Write, fake::TIME, 1};
    TEST_ASSERT_TRUE(startSession(true));
    TEST_ASSERT_EQUAL(Reason::Accepted, run());
    TEST_ASSERT_TRUE(fake::linkUp());
}

void test_session_of_a_lasting_connection_writes_the_time_twice_and_stays()
{
    TEST_ASSERT_TRUE(startSession(true));
    TEST_ASSERT_EQUAL(Reason::Accepted, run());
    TEST_ASSERT_EQUAL(2, fake::askedCount("write 001a"));
    TEST_ASSERT_TRUE(fake::linkUp());
}

// Without any GPS time (no fix since the GPS came on, nor one in the last 10 minutes) the session ends at the time
// and writes none.
void test_session_ends_at_the_time_without_any_gps_time()
{
    fake::gpsOn = true;
    TEST_ASSERT_TRUE(newer_session::start(fake::cameraIn(lumix::STATE_PAIRING), fake::record.uuid, false));
    TEST_ASSERT_EQUAL(Reason::Failed, run());
    TEST_ASSERT_EQUAL_STRING("time: no GPS time any more", camera_connection::failure());
    TEST_ASSERT_EQUAL(0, fake::askedCount("write 001a"));
}

void test_session_with_the_clock_off_writes_no_time()
{
    fake::clockOn = false;
    TEST_ASSERT_TRUE(startSession(true));
    TEST_ASSERT_EQUAL(Reason::Accepted, run());
    TEST_ASSERT_EQUAL(0, fake::askedCount("write 001a"));
    TEST_ASSERT_FALSE(newer_session::writesTime());
}

void test_session_ends_when_the_camera_disconnects_in_any_step()
{
    for (const fake::Step &step : fake::NEWER_STEPS) {
        for (const uint8_t reason : {BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION, BLE_HCI_CONNECTION_TIMEOUT}) {
            fake::reset();
            fake::camera.disconnectAt = {step.request, step.handle};
            fake::camera.disconnectReason = reason;
            TEST_ASSERT_TRUE(startSession(false));
            // The camera's own close before it took the card is a card it did not take; a lost link is not.
            const Reason expected = reason == BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION ? Reason::NotTaken
                                                                                         : Reason::EndedEarly;
            TEST_ASSERT_EQUAL_MESSAGE(expected, run(), step.name);
            char failure[64];
            snprintf(failure, sizeof(failure), "%s: the camera disconnected (HCI 0x%02x)", step.name, reason);
            TEST_ASSERT_EQUAL_STRING(failure, camera_connection::failure());
            TEST_ASSERT_FALSE(fake::linkUp());
        }
    }
}

void test_session_ends_when_a_step_gets_no_answer()
{
    for (const fake::Step &step : fake::NEWER_STEPS) {
        fake::reset();
        fake::camera.silent = {step.request, step.handle};
        TEST_ASSERT_TRUE(startSession(false));
        uint32_t took = 0;
        TEST_ASSERT_EQUAL_MESSAGE(Reason::Failed, run(&took), step.name);
        // The connection, the step's limit, then the session waits for the end of the connection it closes.
        TEST_ASSERT_UINT32_WITHIN_MESSAGE(2 * fake::LOOP_STEP_MS, fake::CONNECT_MS + limitOf(step) + fake::CLOSE_MS, took,
                                          step.name);
        char expected[64];
        snprintf(expected, sizeof(expected), "%s: no answer in %lu s", step.name, (unsigned long)(limitOf(step) / 1000));
        TEST_ASSERT_EQUAL_STRING(expected, camera_connection::failure());
        TEST_ASSERT_FALSE_MESSAGE(fake::linkUp(), step.name); // closed by the card
    }
}

void test_session_without_an_answer_to_connect_cancels_it_after_5_s()
{
    fake::camera.answer = fake::Answer::NoAnswer;
    TEST_ASSERT_TRUE(startSession(false));
    uint32_t took = 0;
    TEST_ASSERT_EQUAL(Reason::NoAnswer, run(&took));
    TEST_ASSERT_UINT32_WITHIN(2 * fake::LOOP_STEP_MS, camera_link::CONNECT_TIMEOUT_MS, took);
    TEST_ASSERT_EQUAL_STRING("connect: no answer in 5 s", camera_connection::failure());
    TEST_ASSERT_EQUAL(1, fake::askedCount("close"));
    TEST_ASSERT_FALSE(fake::connectionWanted()); // one that comes up now is closed at once
}

void test_session_takes_another_error_of_the_service_search_as_a_failure_only()
{
    fake::camera.refuse = {Request::Service, 0};
    fake::camera.refuseStatus = 0x0105; // insufficient authentication: not "attribute not found"
    TEST_ASSERT_TRUE(startSession(false));
    TEST_ASSERT_EQUAL(Reason::Failed, run());
    TEST_ASSERT_EQUAL_STRING("service: not found (GATT 0x0105)", camera_connection::failure());
}

void test_session_refused_time_means_an_unknown_card_but_other_refusals_do_not()
{
    fake::camera.refuse = {Request::Write, fake::TIME};
    TEST_ASSERT_TRUE(startSession(false));
    TEST_ASSERT_EQUAL(Reason::Refused, run());

    fake::reset();
    fake::camera.refuse = {Request::Write, fake::DEVICE_ID};
    TEST_ASSERT_TRUE(startSession(false));
    TEST_ASSERT_EQUAL(Reason::Failed, run());
    TEST_ASSERT_EQUAL_STRING("identifier: refused (GATT 0x0103)", camera_connection::failure());
}

void runNewerSessionTests()
{
    RUN_TEST(test_session_introduces_the_card_and_closes_the_connection);
    RUN_TEST(test_session_gives_each_answer_of_the_characteristic_search_its_own_time_limit);
    RUN_TEST(test_session_writes_the_cards_identity_names_and_time);
    RUN_TEST(test_session_needs_an_mtu_for_its_longest_write);
    RUN_TEST(test_session_goes_on_without_the_second_time);
    RUN_TEST(test_session_of_a_lasting_connection_writes_the_time_twice_and_stays);
    RUN_TEST(test_session_with_the_clock_off_writes_no_time);
    RUN_TEST(test_session_ends_at_the_time_without_any_gps_time);
    RUN_TEST(test_session_ends_when_the_camera_disconnects_in_any_step);
    RUN_TEST(test_session_ends_when_a_step_gets_no_answer);
    RUN_TEST(test_session_without_an_answer_to_connect_cancels_it_after_5_s);
    RUN_TEST(test_session_takes_another_error_of_the_service_search_as_a_failure_only);
    RUN_TEST(test_session_refused_time_means_an_unknown_card_but_other_refusals_do_not);
}
