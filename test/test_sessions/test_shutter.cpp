// The remote shutter (shutter.cpp) over the link, against the fake camera (fake.h): the remote control of the
// S5II (docs/PROTOCOL.md), in both dialects.
#include <unity.h>

#include <ble_hci.h>

#include "fake.h"
#include "link_control.h"
#include "lumix.h"
#include "shutter.h"

using shutter::Outcome;

namespace {

bool linkConnected()
{
    return link_control::state() == link_control::State::Connected;
}

bool linkPausing()
{
    return link_control::state() == link_control::State::Pausing;
}

// 'link on' with the paired camera on, a fix and 'shutter on'; connected in this dialect.
void connect(uint8_t dialect = pairing_record::DIALECT_NEWER)
{
    fake::pairCamera(dialect);
    fake::camera.dialect = dialect == pairing_record::DIALECT_NEWER ? fake::Dialect::Newer : fake::Dialect::Older;
    fake::gpsFix = true;
    fake::shutter = true;
    fake::advertise(lumix::STATE_ON);
    link_control::start();
    TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, 10000));
}

void reconnect()
{
    TEST_ASSERT_TRUE(fake::loopUntil(linkPausing, 1000));
    TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, 70000));
}

// The outcome of the last request, waiting for it as the main loop does (10 ms a loop).
Outcome waitForOutcome(uint32_t timeoutMs = 10000)
{
    Outcome outcome = Outcome::None;
    for (uint32_t waited = 0; waited < timeoutMs && outcome == Outcome::None; waited += fake::LOOP_STEP_MS) {
        fake::loop(fake::LOOP_STEP_MS);
        outcome = shutter::takeOutcome();
    }
    return outcome;
}

void expectWrites(std::initializer_list<uint8_t> expected)
{
    TEST_ASSERT_EQUAL(expected.size(), fake::shutterWrites.size());
    size_t i = 0;
    for (uint8_t byte : expected)
        TEST_ASSERT_EQUAL_HEX8(byte, fake::shutterWrites[i++]);
}

// One photo in this dialect: the commands in order, the outcome, the locations before and after.
void checkPhoto(uint8_t dialect)
{
    connect(dialect);
    fake::loop(200); // the first location, and the remote control found before any request
    TEST_ASSERT_EQUAL(1, fake::askedCount("shutter service"));
    const int before = fake::askedCount(dialect == pairing_record::DIALECT_NEWER ? "write 0022" : "write 0050");
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Taken);
    fake::loop(1000); // the leave has been sent
    expectWrites({0x01, 0x02, 0x04, 0x05, 0x03});
    TEST_ASSERT_TRUE(linkConnected());
    fake::loop(30000);
    TEST_ASSERT_TRUE(fake::askedCount(dialect == pairing_record::DIALECT_NEWER ? "write 0022" : "write 0050") > before);
}

} // namespace

void test_a_photo_in_the_newer_dialect()
{
    checkPhoto(pairing_record::DIALECT_NEWER);
}

void test_a_photo_in_the_older_dialect()
{
    checkPhoto(pairing_record::DIALECT_OLDER);
}

void test_the_remote_control_is_found_once_per_connection_when_on()
{
    connect();
    fake::loop(3000);
    TEST_ASSERT_EQUAL(1, fake::askedCount("shutter service"));
    fake::endConnection(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    reconnect();
    fake::loop(3000);
    TEST_ASSERT_EQUAL(2, fake::askedCount("shutter service"));

    fake::reset();
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    fake::gpsFix = true;
    fake::advertise(lumix::STATE_ON); // off
    link_control::start();
    TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, 10000));
    fake::loop(5000);
    TEST_ASSERT_EQUAL(0, fake::askedCount("shutter service"));
}

void test_a_request_before_the_remote_control_is_found_finds_it_first()
{
    connect();
    fake::loop(50); // the first location may not have gone yet
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Taken);
    TEST_ASSERT_EQUAL(1, fake::askedCount("shutter service"));
    fake::loop(1000);
    expectWrites({0x01, 0x02, 0x04, 0x05, 0x03});
}

void test_a_camera_without_the_remote_control_refuses()
{
    connect();
    fake::camera.shutter = false;
    fake::loop(50);
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
    TEST_ASSERT_TRUE(fake::shutterWrites.empty());
    TEST_ASSERT_TRUE(fake::logged("no remote control on this camera"));
    fake::loop(2000);
    TEST_ASSERT_TRUE(linkConnected());
}

void test_a_refused_enter_is_a_refusal()
{
    connect();
    fake::loop(200);
    fake::camera.shutterAnswers[0] = 0x03;
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
    TEST_ASSERT_TRUE(fake::logged("the camera answered 0x03"));
    expectWrites({0x01, 0x03});
    TEST_ASSERT_TRUE(linkConnected());
}

void test_a_refused_second_enter_is_a_refusal()
{
    connect();
    fake::loop(200);
    fake::camera.shutterAnswers[1] = 0x02;
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
    expectWrites({0x01, 0x02, 0x03});
}

void test_a_camera_that_does_not_answer_the_enter()
{
    connect();
    fake::loop(200);
    fake::camera.shutterAnswers[0] = 0xFF;
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
    expectWrites({0x01, 0x03});
    TEST_ASSERT_TRUE(linkConnected());
}

void test_a_refused_shutter_press_ends_the_photo()
{
    connect();
    fake::loop(200);
    fake::camera.refuse = {fake::Request::Write, fake::SHUTTER_COMMAND, 2}; // 01 and 02 go, 04 does not
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
    expectWrites({0x01, 0x02});
    TEST_ASSERT_TRUE(fake::logged("refused (GATT 0x"));
    TEST_ASSERT_TRUE(linkConnected());
}

void test_a_camera_that_stops_answering_ends_the_connection()
{
    connect();
    fake::loop(200);
    fake::camera.silent = {fake::Request::Write, fake::SHUTTER_COMMAND}; // no answer to any write of it
    link_control::requestShutter();
    TEST_ASSERT_TRUE(fake::loopUntil(linkPausing, 10000));
    TEST_ASSERT_TRUE(shutter::takeOutcome() == Outcome::Refused);
    TEST_ASSERT_TRUE(fake::logged("remote control: no answer in time"));
}

// A disconnect after each number of writes: refused, the next connection starts over, a new photo works.
void test_a_disconnect_during_a_photo_resets_everything()
{
    for (size_t after = 0; after < 5; after++) {
        fake::reset();
        connect();
        fake::loop(200);
        fake::answerMs = 50; // one command at a time
        link_control::requestShutter();
        for (int i = 0; i < 200 && fake::shutterWrites.size() < after; i++)
            fake::loop(10);
        TEST_ASSERT_EQUAL_MESSAGE(after, fake::shutterWrites.size(), "the photo got this far");
        fake::endConnection(BLE_HCI_CONNECTION_TIMEOUT);
        reconnect();
        TEST_ASSERT_TRUE_MESSAGE(shutter::takeOutcome() == Outcome::Refused, "outcome");
        fake::shutterWrites.clear();
        link_control::requestShutter();
        TEST_ASSERT_TRUE_MESSAGE(waitForOutcome() == Outcome::Taken, "a new photo");
    }
}

void test_a_request_without_a_connection_is_refused()
{
    link_control::requestShutter();
    TEST_ASSERT_TRUE(shutter::takeOutcome() == Outcome::Refused);
    TEST_ASSERT_TRUE(fake::logged("shutter: refused - no camera is connected"));
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    link_control::start(); // looking for it, without a fix
    fake::loop(1000);
    link_control::requestShutter();
    TEST_ASSERT_TRUE(shutter::takeOutcome() == Outcome::Refused);
}

void test_answers_are_enabled_when_the_camera_asks_for_that()
{
    connect();
    fake::camera.shutterNeedsCccd = true;
    fake::loop(200);
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Taken);
    TEST_ASSERT_EQUAL(1, fake::askedCount("write 0065"));
    const std::vector<uint8_t> value = fake::written(fake::SHUTTER_ANSWER_CCCD);
    TEST_ASSERT_EQUAL(2, value.size());
    TEST_ASSERT_EQUAL_HEX8(0x01, value[0]);

    fake::reset();
    connect();
    fake::camera.shutterCccd = false; // the S5II: no CCCD after the answers; it answers all the same
    fake::loop(200);
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Taken);
    TEST_ASSERT_EQUAL(0, fake::askedCount("write 0065"));
}

void test_a_write_the_softdevice_refuses_ends_the_photo()
{
    connect();
    fake::loop(200);
    fake::camera.deny = {fake::Request::Write, fake::SHUTTER_COMMAND}; // the first enter already
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
    TEST_ASSERT_TRUE(fake::shutterWrites.empty());
    TEST_ASSERT_TRUE(linkConnected());

    fake::camera.deny = {fake::Request::Write, fake::SHUTTER_COMMAND, 4}; // the leave after the photo
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Taken);
    expectWrites({0x01, 0x02, 0x04, 0x05});
}

void test_a_second_request_during_a_photo_is_ignored()
{
    connect();
    fake::loop(200);
    link_control::requestShutter();
    fake::loop(30);
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Taken);
    fake::loop(2000);
    expectWrites({0x01, 0x02, 0x04, 0x05, 0x03});
    TEST_ASSERT_TRUE(shutter::takeOutcome() == Outcome::None);
}

void test_the_shutter_is_held_down_at_least_100_ms()
{
    connect();
    fake::loop(200);
    link_control::requestShutter();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::shutterWrites.size() >= 3; }, 5000)); // 04 written
    fake::loop(80);
    TEST_ASSERT_EQUAL(3, fake::shutterWrites.size()); // not up yet
    fake::loop(300);
    TEST_ASSERT_TRUE(fake::shutterWrites.size() >= 4);
}

void runShutterTests()
{
    RUN_TEST(test_a_photo_in_the_newer_dialect);
    RUN_TEST(test_a_photo_in_the_older_dialect);
    RUN_TEST(test_the_remote_control_is_found_once_per_connection_when_on);
    RUN_TEST(test_a_request_before_the_remote_control_is_found_finds_it_first);
    RUN_TEST(test_a_camera_without_the_remote_control_refuses);
    RUN_TEST(test_a_refused_enter_is_a_refusal);
    RUN_TEST(test_a_refused_second_enter_is_a_refusal);
    RUN_TEST(test_a_camera_that_does_not_answer_the_enter);
    RUN_TEST(test_a_refused_shutter_press_ends_the_photo);
    RUN_TEST(test_a_camera_that_stops_answering_ends_the_connection);
    RUN_TEST(test_a_disconnect_during_a_photo_resets_everything);
    RUN_TEST(test_a_request_without_a_connection_is_refused);
    RUN_TEST(test_answers_are_enabled_when_the_camera_asks_for_that);
    RUN_TEST(test_a_write_the_softdevice_refuses_ends_the_photo);
    RUN_TEST(test_a_second_request_during_a_photo_is_ignored);
    RUN_TEST(test_the_shutter_is_held_down_at_least_100_ms);
}
