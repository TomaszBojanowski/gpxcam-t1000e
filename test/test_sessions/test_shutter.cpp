// The shutter (shutter.cpp) over the link, against the fake camera (fake.h): its service as on the S5II
// (docs/PROTOCOL.md), in both dialects.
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
void connect(fake::Dialect dialect = fake::Dialect::Newer)
{
    fake::pairCamera(dialect == fake::Dialect::Newer ? pairing_record::DIALECT_NEWER : pairing_record::DIALECT_OLDER);
    fake::camera.dialect = dialect;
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
void checkPhoto(fake::Dialect dialect)
{
    const char *const location = dialect == fake::Dialect::Newer ? "write 0022" : "write 0050";
    connect(dialect);
    fake::loop(200); // the first location
    const int before = fake::askedCount(location);
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Taken);
    fake::loop(1000); // the leave has been sent
    expectWrites({0x01, 0x02, 0x04, 0x05, 0x03});
    TEST_ASSERT_TRUE(linkConnected());
    fake::loop(30000);
    TEST_ASSERT_TRUE(fake::askedCount(location) > before);
}

} // namespace

void test_a_photo_in_the_newer_dialect()
{
    checkPhoto(fake::Dialect::Newer);
}

// The S5II with the key, and the S5 in the clear.
void test_a_photo_in_the_older_dialect()
{
    checkPhoto(fake::Dialect::Older);
    fake::reset();
    checkPhoto(fake::Dialect::OlderPlain);
}

// The search goes to the camera only for a double click; the next photo of the connection needs none.
void test_the_first_double_click_of_a_connection_finds_the_shutter()
{
    connect();
    fake::loop(60000);
    TEST_ASSERT_EQUAL(0, fake::askedCount("shutter service"));
    for (int photo = 0; photo < 2; photo++) {
        link_control::requestShutter();
        TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Taken);
        fake::loop(1000);
        TEST_ASSERT_EQUAL(1, fake::askedCount("shutter service"));
    }
    expectWrites({0x01, 0x02, 0x04, 0x05, 0x03, 0x01, 0x02, 0x04, 0x05, 0x03});
    fake::endConnection(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    reconnect();
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Taken);
    TEST_ASSERT_EQUAL(2, fake::askedCount("shutter service"));
}

// A camera that answers none of the searches: the connection lasts until a double click asks it.
void test_a_camera_that_does_not_answer_the_search()
{
    for (const fake::Request search : {fake::Request::ShutterService, fake::Request::ShutterCharacteristics,
                                       fake::Request::Descriptors}) {
        fake::reset();
        connect();
        fake::camera.silent = {search, search == fake::Request::Descriptors ? fake::SHUTTER_ANSWER_CCCD : (uint16_t)0};
        fake::loop(180000);
        TEST_ASSERT_TRUE(linkConnected());
        TEST_ASSERT_TRUE(fake::askedCount("write 0022") >= 6); // every 25 s
        link_control::requestShutter();
        TEST_ASSERT_TRUE(fake::loopUntil(linkPausing, 10000));
        TEST_ASSERT_TRUE(shutter::takeOutcome() == Outcome::Refused);
        TEST_ASSERT_TRUE(fake::logged("shutter: no answer in time"));
        TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, 70000));
    }
}

// The SoftDevice refuses a search or a write: refused, or (the answers) it goes on without.
void test_a_search_the_softdevice_refuses()
{
    for (const fake::Request search : {fake::Request::ShutterService, fake::Request::ShutterCharacteristics}) {
        fake::reset();
        connect();
        fake::loop(200);
        fake::camera.deny = {search};
        for (int photo = 0; photo < 2; photo++) {
            link_control::requestShutter();
            TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
        }
        TEST_ASSERT_TRUE(fake::logged("search refused by the SoftDevice"));
        TEST_ASSERT_EQUAL(1, fake::askedCount("shutter service")); // known by then
        TEST_ASSERT_TRUE(linkConnected());
    }
    for (const bool descriptors : {true, false}) {
        fake::reset();
        connect();
        fake::loop(200);
        fake::camera.shutterNeedsCccd = !descriptors;
        fake::camera.deny = descriptors ? fake::Trigger{fake::Request::Descriptors, fake::SHUTTER_ANSWER_CCCD}
                                        : fake::Trigger{fake::Request::Write, fake::SHUTTER_ANSWER_CCCD};
        link_control::requestShutter();
        if (descriptors)
            TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Taken);
        else // without its CCCD this camera answers nothing
            TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
    }
}

void test_a_failed_service_search_is_not_the_absence_of_the_service()
{
    connect();
    fake::loop(200);
    fake::camera.refuse = {fake::Request::ShutterService, 0};
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
    TEST_ASSERT_TRUE(fake::logged("the service search failed"));
    TEST_ASSERT_FALSE(fake::logged("no such service"));
    fake::reset();
    connect();
    fake::loop(200);
    fake::camera.shutter = false;
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
    TEST_ASSERT_TRUE(fake::logged("no such service"));
}

// The command writable with a response and the answer notifying, or the camera is not used.
void test_a_shutter_with_other_properties_is_not_used()
{
    for (const bool command : {true, false}) {
        fake::reset();
        connect();
        fake::loop(200);
        (command ? fake::camera.shutterCommandProperties : fake::camera.shutterAnswerProperties) =
            command ? camera_link::PROPERTY_WRITE_NO_RESPONSE : camera_link::PROPERTY_INDICATE;
        link_control::requestShutter();
        TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
        TEST_ASSERT_TRUE(fake::logged("its characteristics are not there or not as expected"));
        TEST_ASSERT_TRUE(fake::shutterWrites.empty());
    }
}

void test_the_shutters_discovery_in_several_answers()
{
    connect();
    fake::loop(200);
    fake::camera.shutterInParts = true;
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Taken);
    TEST_ASSERT_TRUE(fake::askedCount("shutter characteristics") >= 2);

    fake::reset();
    connect();
    fake::loop(200);
    fake::camera.shutterNeedsCccd = fake::camera.shutterCccdLate = true;
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Taken);
    TEST_ASSERT_EQUAL(1, fake::askedCount("write 0066"));
    TEST_ASSERT_EQUAL(1, fake::askedCount("descriptors 0066"));

    fake::reset();
    connect();
    fake::loop(200);
    fake::camera.shutterEnd = fake::SHUTTER_ANSWER; // nothing after the answer's value
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Taken);
    TEST_ASSERT_EQUAL(0, fake::askedCount("descriptors 0065"));
}

void test_refused_writes_that_do_not_end_the_photo()
{
    connect();
    fake::loop(200);
    fake::camera.shutterNeedsCccd = true;
    fake::camera.refuse = {fake::Request::Write, fake::SHUTTER_ANSWER_CCCD};
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused); // this camera answers only when its CCCD is written
    TEST_ASSERT_TRUE(fake::logged("shutter: answers not enabled (GATT 0x"));

    fake::reset();
    connect();
    fake::loop(200);
    fake::camera.refuse = {fake::Request::Write, fake::SHUTTER_COMMAND, 4}; // the leave
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Taken);
    fake::loop(1000);
    TEST_ASSERT_TRUE(fake::logged("shutter: leaving refused (GATT 0x"));
}

// After a photo nothing is left to leave: a first enter the camera refuses is followed by no leave.
void test_the_card_leaves_only_what_it_entered()
{
    connect();
    fake::loop(200);
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Taken);
    fake::loop(1000);
    const int writes = fake::askedCount("write 0062");
    fake::camera.refuse = {fake::Request::Write, fake::SHUTTER_COMMAND};
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
    fake::loop(1000);
    TEST_ASSERT_EQUAL(writes + 1, fake::askedCount("write 0062")); // the enter, and no leave
    fake::camera.refuse = {};
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Taken);
}

void test_an_answer_before_the_write_response_and_an_empty_one()
{
    connect();
    fake::loop(200);
    fake::camera.shutterAnswerFirst = true;
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Taken);
    fake::loop(1000);
    expectWrites({0x01, 0x02, 0x04, 0x05, 0x03});

    fake::camera.shutterAnswers[0] = 0xFF;
    fake::shutterWrites.clear();
    link_control::requestShutter();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::shutterWrites.size() == 1; }, 2000));
    fake::notify(fake::SHUTTER_ANSWER, std::vector<uint8_t>{});
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
    TEST_ASSERT_TRUE(fake::logged("the camera answered 0xff"));
}

// 2 s: the recording has answers within 0.1 s.
void test_the_camera_has_two_seconds_to_answer_the_enter()
{
    connect();
    fake::loop(200);
    fake::camera.shutterAnswers[0] = 0xFF;
    link_control::requestShutter();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::shutterWrites.size() == 1; }, 2000));
    fake::loop(1700);
    TEST_ASSERT_TRUE(shutter::takeOutcome() == Outcome::None);
    TEST_ASSERT_TRUE(waitForOutcome(600) == Outcome::Refused);
}

void test_link_off_ends_the_photo()
{
    for (size_t after = 0; after < 4; after++) {
        fake::reset();
        connect();
        fake::loop(200);
        fake::answerMs = 50;
        link_control::requestShutter();
        for (int i = 0; i < 200 && fake::shutterWrites.size() < after; i++)
            fake::loop(10);
        link_control::stop(false);
        TEST_ASSERT_TRUE(shutter::takeOutcome() == Outcome::Refused);
        TEST_ASSERT_EQUAL(1, fake::loggedCount("refused - the connection ended"));
        fake::loop(5000);
        TEST_ASSERT_EQUAL(after, fake::shutterWrites.size());
        TEST_ASSERT_TRUE(shutter::takeOutcome() == Outcome::None);
        link_control::requestShutter();
        TEST_ASSERT_TRUE(shutter::takeOutcome() == Outcome::Refused);
    }
}

void test_a_camera_without_the_shutter_service_refuses()
{
    connect();
    fake::camera.shutter = false;
    fake::loop(50);
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
    TEST_ASSERT_TRUE(fake::shutterWrites.empty());
    TEST_ASSERT_TRUE(fake::logged("shutter: refused - not on this camera"));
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
    TEST_ASSERT_TRUE(fake::logged("shutter: no answer in time"));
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
    // the S5II: no CCCD after the answers; it answers all the same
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
    fake::loop(80);
    TEST_ASSERT_TRUE(fake::shutterWrites.size() >= 4);
}

void runShutterTests()
{
    RUN_TEST(test_a_photo_in_the_newer_dialect);
    RUN_TEST(test_a_photo_in_the_older_dialect);
    RUN_TEST(test_the_first_double_click_of_a_connection_finds_the_shutter);
    RUN_TEST(test_a_camera_that_does_not_answer_the_search);
    RUN_TEST(test_a_search_the_softdevice_refuses);
    RUN_TEST(test_a_failed_service_search_is_not_the_absence_of_the_service);
    RUN_TEST(test_a_shutter_with_other_properties_is_not_used);
    RUN_TEST(test_the_shutters_discovery_in_several_answers);
    RUN_TEST(test_refused_writes_that_do_not_end_the_photo);
    RUN_TEST(test_the_card_leaves_only_what_it_entered);
    RUN_TEST(test_an_answer_before_the_write_response_and_an_empty_one);
    RUN_TEST(test_the_camera_has_two_seconds_to_answer_the_enter);
    RUN_TEST(test_link_off_ends_the_photo);
    RUN_TEST(test_a_camera_without_the_shutter_service_refuses);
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
