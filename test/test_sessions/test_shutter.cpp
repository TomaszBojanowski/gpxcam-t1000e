// The shutter (shutter.cpp) over the link, against the fake camera (fake.h): its service as on the S5II
// (docs/PROTOCOL.md), in both dialects.
#include <unity.h>

#include <ble_hci.h>
#include <string>

#include "fake.h"
#include "link_control.h"
#include "lumix.h"
#include "shutter.h"

using shutter::Outcome;

namespace {

// Past the end of a photo: the down (0.8 s) and the leave 2 s after the up.
constexpr uint32_t LEFT_MS = 3500;

std::string asked(const char *request, uint16_t handle)
{
    char text[32];
    snprintf(text, sizeof(text), "%s %04x", request, handle);
    return text;
}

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
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
    fake::loop(LEFT_MS); // the leave has been sent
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
    TEST_ASSERT_EQUAL(0, fake::askedCount(fake::shutterServiceAsked()));
    for (int photo = 0; photo < 2; photo++) {
        link_control::requestShutter();
        TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
        fake::loop(LEFT_MS);
        TEST_ASSERT_EQUAL(1, fake::askedCount(fake::shutterServiceAsked()));
    }
    expectWrites({0x01, 0x02, 0x04, 0x05, 0x03, 0x01, 0x02, 0x04, 0x05, 0x03});
    fake::endConnection(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    reconnect();
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
    TEST_ASSERT_EQUAL(2, fake::askedCount(fake::shutterServiceAsked()));
}

// A camera that answers none of the searches: the connection lasts until a double click asks it.
void test_a_camera_that_does_not_answer_the_search()
{
    for (const fake::Request search : {fake::Request::ShutterService, fake::Request::ShutterCharacteristics,
                                       fake::Request::Descriptors}) {
        fake::reset();
        connect();
        fake::camera.silent = {search, search == fake::Request::Descriptors ? fake::shutterCccdHandle() : (uint16_t)0};
        fake::loop(180000);
        TEST_ASSERT_TRUE(linkConnected());
        TEST_ASSERT_TRUE(fake::askedCount("write 0022") >= 6); // every 25 s
        link_control::requestShutter();
        TEST_ASSERT_TRUE(fake::loopUntil(linkPausing, 10000));
        TEST_ASSERT_TRUE(shutter::takeOutcome() == Outcome::Refused);
        TEST_ASSERT_TRUE(fake::logged("shutter: no answer to the search in time"));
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
        TEST_ASSERT_EQUAL(1, fake::askedCount(fake::shutterServiceAsked())); // known by then
        TEST_ASSERT_TRUE(linkConnected());
    }
    for (const bool descriptors : {true, false}) {
        fake::reset();
        connect();
        fake::loop(200);
        fake::camera.shutterNeedsCccd = !descriptors;
        fake::camera.deny = descriptors ? fake::Trigger{fake::Request::Descriptors, fake::shutterCccdHandle()}
                                        : fake::Trigger{fake::Request::Write, fake::shutterCccdHandle()};
        link_control::requestShutter();
        if (descriptors)
            TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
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
    connect(fake::Dialect::Older);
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
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
    TEST_ASSERT_TRUE(fake::askedCount("shutter characteristics") >= 2);

    fake::reset();
    connect();
    fake::loop(200);
    fake::camera.shutterNeedsCccd = fake::camera.shutterCccdLate = true;
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
    TEST_ASSERT_EQUAL(1, fake::askedCount(asked("write", fake::shutterLateCccdHandle()).c_str()));
    TEST_ASSERT_EQUAL(1, fake::askedCount(asked("descriptors", fake::shutterLateCccdHandle()).c_str()));

    fake::reset();
    connect();
    fake::loop(200);
    fake::camera.shutterEnd = fake::shutterAnswerHandle(); // nothing after the answer's value
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
    TEST_ASSERT_EQUAL(0, fake::askedCount(asked("descriptors", fake::shutterCccdHandle()).c_str()));
}

void test_refused_writes_that_do_not_end_the_photo()
{
    connect();
    fake::loop(200);
    fake::camera.shutterNeedsCccd = true;
    fake::camera.refuse = {fake::Request::Write, fake::shutterCccdHandle()};
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused); // this camera answers only when its CCCD is written
    TEST_ASSERT_TRUE(fake::logged("shutter: answers not enabled (GATT 0x"));

    fake::reset();
    connect();
    fake::loop(200);
    fake::camera.refuse = {fake::Request::Write, fake::shutterCommandHandle(), 4}; // the leave
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
    fake::loop(LEFT_MS);
    TEST_ASSERT_TRUE(fake::logged("shutter: leaving refused (GATT 0x"));
}

// After a photo nothing is left to leave: a first enter the camera refuses is followed by no leave.
void test_the_card_leaves_only_what_it_entered()
{
    connect();
    fake::loop(200);
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
    fake::loop(LEFT_MS);
    const int writes = fake::askedCount(asked("write", fake::shutterCommandHandle()).c_str());
    fake::camera.refuse = {fake::Request::Write, fake::shutterCommandHandle()};
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
    fake::loop(LEFT_MS);
    // the enter, and no leave
    TEST_ASSERT_EQUAL(writes + 1, fake::askedCount(asked("write", fake::shutterCommandHandle()).c_str()));
    fake::camera.refuse = {};
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
}

void test_an_answer_before_the_write_response_and_an_empty_one()
{
    connect();
    fake::loop(200);
    fake::camera.shutterAnswerFirst = true;
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
    fake::loop(LEFT_MS);
    expectWrites({0x01, 0x02, 0x04, 0x05, 0x03});

    fake::camera.shutterAnswers[0] = 0xFF;
    fake::shutterWrites.clear();
    link_control::requestShutter();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::shutterWrites.size() == 1; }, 2000));
    fake::notify(fake::shutterAnswerHandle(), std::vector<uint8_t>{});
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

// In both dialects: the newer one's characteristics missing from its service, the older one's service missing. Neither
// looks for the other's.
void test_a_camera_without_the_shutter_is_not_supported()
{
    for (const fake::Dialect dialect : {fake::Dialect::Newer, fake::Dialect::Older, fake::Dialect::OlderPlain}) {
        fake::reset();
        connect(dialect);
        fake::camera.newerShutter = fake::camera.shutter = false;
        fake::loop(50);
        for (int photo = 0; photo < 2; photo++) {
            link_control::requestShutter();
            TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
        }
        TEST_ASSERT_TRUE(fake::shutterWrites.empty());
        TEST_ASSERT_EQUAL(2, fake::loggedCount("shutter: not supported by this camera"));
        TEST_ASSERT_EQUAL(1, fake::askedCount(fake::shutterServiceAsked()));
        TEST_ASSERT_EQUAL(0, fake::askedCount(dialect == fake::Dialect::Newer ? "shutter service"
                                                                                : "newer shutter service"));
        fake::loop(2000);
        TEST_ASSERT_TRUE(linkConnected());
    }
}

// The newer dialect does not use the older one's service, although the S5II has it.
void test_each_dialect_uses_its_own_shutter()
{
    for (const fake::Dialect dialect : {fake::Dialect::Newer, fake::Dialect::Older}) {
        fake::reset();
        connect(dialect);
        fake::loop(200);
        link_control::requestShutter();
        TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
        fake::loop(LEFT_MS);
        expectWrites({0x01, 0x02, 0x04, 0x05, 0x03});
        TEST_ASSERT_EQUAL(1, fake::askedCount(fake::shutterServiceAsked()));
        TEST_ASSERT_EQUAL(0, fake::askedCount(dialect == fake::Dialect::Newer ? "shutter service"
                                                                                : "newer shutter service"));
        TEST_ASSERT_TRUE(fake::askedCount(asked("write", fake::shutterCommandHandle()).c_str()) >= 5);
    }
}

// The refusal names the command the camera left unanswered or refused.
void test_the_refusal_names_the_command()
{
    struct Case {
        const char *text;
        fake::Trigger refuse;
        fake::Trigger deny;
        bool silent;
        uint8_t answers[2];
    };
    const fake::Trigger none = {};
    const uint16_t any = 0;
    const Case cases[] = {
        {"the camera does not answer 01", none, none, false, {0xFF, lumix::SHUTTER_ANSWER_OK}},
        {"the camera does not answer 02", none, none, false, {lumix::SHUTTER_ANSWER_OK, 0xFF}},
        {"the camera answered 0x03 to 01", none, none, false, {0x03, lumix::SHUTTER_ANSWER_OK}},
        {"the camera answered 0x02 to 02", none, none, false, {lumix::SHUTTER_ANSWER_OK, 0x02}},
        {"refused (GATT 0x", {fake::Request::Write, any, 0}, none, false, {0, 0}},
        {" at 02", {fake::Request::Write, any, 1}, none, false, {0, 0}},
        {" at 04", {fake::Request::Write, any, 2}, none, false, {0, 0}},
        {" at 05", {fake::Request::Write, any, 3}, none, false, {0, 0}},
        {"the SoftDevice refused 04", none, {fake::Request::Write, any, 2}, false, {0, 0}},
    };
    for (const Case &one : cases) {
        fake::reset();
        connect();
        fake::loop(200);
        link_control::requestShutter(); // finds the shutter before anything goes wrong
        TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
        fake::loop(LEFT_MS);
        fake::clearLog();
        if (one.answers[0] != 0 || one.answers[1] != 0) {
            fake::camera.shutterAnswers[0] = one.answers[0];
            fake::camera.shutterAnswers[1] = one.answers[1];
        }
        fake::camera.refuse = one.refuse.request == fake::Request::None ? fake::Trigger{}
                                                                         : fake::Trigger{one.refuse.request,
                                                                                         fake::shutterCommandHandle(),
                                                                                         one.refuse.skip};
        fake::camera.deny = one.deny.request == fake::Request::None ? fake::Trigger{}
                                                                     : fake::Trigger{one.deny.request,
                                                                                     fake::shutterCommandHandle(),
                                                                                     one.deny.skip};
        link_control::requestShutter();
        TEST_ASSERT_TRUE_MESSAGE(waitForOutcome() == Outcome::Refused, one.text);
        TEST_ASSERT_TRUE_MESSAGE(fake::logged(one.text), one.text);
    }
}

// The write response that never comes names the command too; a connection that ends says how far it came.
void test_the_end_of_the_connection_names_the_command()
{
    connect();
    fake::loop(200);
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
    fake::loop(LEFT_MS);
    fake::camera.silent = {fake::Request::Write, fake::shutterCommandHandle(), 2}; // the down
    link_control::requestShutter();
    TEST_ASSERT_TRUE(fake::loopUntil(linkPausing, 10000));
    TEST_ASSERT_TRUE(shutter::takeOutcome() == Outcome::Refused);
    TEST_ASSERT_TRUE(fake::logged("shutter: no answer to 04 in time"));

    fake::reset();
    connect();
    fake::loop(200);
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
    fake::loop(LEFT_MS);
    fake::camera.shutterAnswers[0] = 0xFF;
    const size_t writes = fake::shutterWrites.size();
    link_control::requestShutter();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::shutterWrites.size() >= 6; }, 5000));
    TEST_ASSERT_TRUE(fake::shutterWrites.size() > writes);
    fake::endConnection(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    fake::loop(50);
    TEST_ASSERT_TRUE(fake::logged("shutter: refused - the connection ended at 01"));
    TEST_ASSERT_TRUE(shutter::takeOutcome() == Outcome::Refused);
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
    fake::camera.refuse = {fake::Request::Write, fake::shutterCommandHandle(), 2}; // 01 and 02 go, 04 does not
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
    fake::camera.silent = {fake::Request::Write, fake::shutterCommandHandle()}; // no answer to any write of it
    link_control::requestShutter();
    TEST_ASSERT_TRUE(fake::loopUntil(linkPausing, 10000));
    TEST_ASSERT_TRUE(shutter::takeOutcome() == Outcome::Refused);
    TEST_ASSERT_TRUE(fake::logged("shutter: no answer to 01 in time"));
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
        TEST_ASSERT_TRUE_MESSAGE(waitForOutcome() == Outcome::Accepted, "a new photo");
    }
}

void test_a_request_without_a_connection_is_refused()
{
    link_control::requestShutter();
    TEST_ASSERT_TRUE(shutter::takeOutcome() == Outcome::Refused);
    TEST_ASSERT_TRUE(fake::logged("shutter: refused - no camera is connected"));
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    link_control::start(); // looking for it, without a fix
    fake::loop(LEFT_MS);
    link_control::requestShutter();
    TEST_ASSERT_TRUE(shutter::takeOutcome() == Outcome::Refused);
}

void test_answers_are_enabled_when_the_camera_asks_for_that()
{
    connect();
    fake::camera.shutterNeedsCccd = true;
    fake::loop(200);
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
    TEST_ASSERT_EQUAL(1, fake::askedCount(asked("write", fake::shutterCccdHandle()).c_str()));
    const std::vector<uint8_t> value = fake::written(fake::shutterCccdHandle());
    TEST_ASSERT_EQUAL(2, value.size());
    TEST_ASSERT_EQUAL_HEX8(0x01, value[0]);

    fake::reset();
    connect();
    // the S5II: no CCCD after the answers; it answers all the same
    fake::loop(200);
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
    TEST_ASSERT_EQUAL(0, fake::askedCount(asked("write", fake::shutterCccdHandle()).c_str()));
}

void test_a_write_the_softdevice_refuses_ends_the_photo()
{
    connect();
    fake::loop(200);
    fake::camera.deny = {fake::Request::Write, fake::shutterCommandHandle()}; // the first enter already
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
    TEST_ASSERT_TRUE(fake::shutterWrites.empty());
    TEST_ASSERT_TRUE(linkConnected());

    fake::camera.deny = {fake::Request::Write, fake::shutterCommandHandle(), 4}; // the leave after the photo
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
    expectWrites({0x01, 0x02, 0x04, 0x05});
}

// Only a double click during the press itself (04 to 05) is ignored.
void test_a_double_click_during_the_press_is_ignored()
{
    for (const uint32_t after : {250u, 700u}) { // the down is held from about 0.1 to 0.9 s
        fake::reset();
        connect();
        fake::loop(200);
        link_control::requestShutter();
        TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted); // finds the shutter
        fake::loop(LEFT_MS);
        fake::shutterWrites.clear();
        link_control::requestShutter();
        TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::shutterWrites.size() >= 3; }, 5000)); // 04 written
        fake::loop(after);
        link_control::requestShutter();
        TEST_ASSERT_EQUAL(1, fake::loggedCount("shutter: ignored - the shutter is down"));
        fake::loop(6000);
        expectWrites({0x01, 0x02, 0x04, 0x05, 0x03});
        TEST_ASSERT_TRUE(shutter::takeOutcome() == Outcome::Accepted);
        TEST_ASSERT_TRUE(shutter::takeOutcome() == Outcome::None);
    }
}

// While the card waits to leave, the camera is still entered: another double click presses at once, without entering
// again, and the 2 s to the leave start over.
void test_a_double_click_before_the_leave_takes_another_photo_at_once()
{
    for (const fake::Dialect dialect : {fake::Dialect::Newer, fake::Dialect::Older}) {
        fake::reset();
        connect(dialect);
        fake::loop(200);
        link_control::requestShutter();
        TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
        fake::loop(1500); // after the up, before the leave
        fake::shutterWrites.clear();
        link_control::requestShutter();
        fake::loop(100);
        expectWrites({0x04}); // at once, and no 01, 02
        TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
        fake::loop(1900);
        expectWrites({0x04, 0x05}); // the 2 s start over
        fake::loop(400);
        expectWrites({0x04, 0x05, 0x03});
    }
}

// The natural rhythm of one photo after another: one entry and one leave for all of them.
void test_five_photos_in_a_row()
{
    connect();
    fake::loop(200);
    for (int photo = 0; photo < 5; photo++) {
        link_control::requestShutter();
        TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
        fake::loop(1500);
    }
    fake::loop(LEFT_MS);
    expectWrites({0x01, 0x02, 0x04, 0x05, 0x04, 0x05, 0x04, 0x05, 0x04, 0x05, 0x04, 0x05, 0x03});
    TEST_ASSERT_EQUAL(0, fake::loggedCount("shutter: ignored"));
    TEST_ASSERT_EQUAL(1, fake::loggedCount("shutter: 01 +0 ms (")); // the times: a line for each photo
    TEST_ASSERT_EQUAL(4, fake::loggedCount("shutter: 04 +0 ms ("));
    TEST_ASSERT_TRUE(fake::logged("03 +"));
    TEST_ASSERT_TRUE(linkConnected());
}

// Clicks before the press (the search, the enters): one more photo after it, the next ones ignored.
void test_double_clicks_before_the_press()
{
    connect();
    fake::loop(200);
    link_control::requestShutter(); // the search and the enters come first
    fake::loop(20);
    link_control::requestShutter();
    link_control::requestShutter();
    TEST_ASSERT_EQUAL(1, fake::loggedCount("shutter: ignored - another photo waits already"));
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
    fake::loop(LEFT_MS);
    expectWrites({0x01, 0x02, 0x04, 0x05, 0x04, 0x05, 0x03});

    fake::reset(); // a photo that is refused takes the waiting one with it
    connect();
    fake::loop(200);
    fake::camera.shutterAnswers[1] = 0xFF;
    link_control::requestShutter();
    fake::loop(20);
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
    fake::loop(LEFT_MS);
    expectWrites({0x01, 0x02, 0x03});
    TEST_ASSERT_TRUE(shutter::takeOutcome() == Outcome::None);
}

// A press that fails after others: refused, and the card leaves.
void test_a_refused_press_after_a_photo_leaves()
{
    connect();
    fake::loop(200);
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
    fake::loop(500);
    fake::camera.refuse = {fake::Request::Write, fake::shutterCommandHandle()};
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
    TEST_ASSERT_TRUE(fake::logged("refused (GATT 0x"));
    fake::camera.refuse = {};
    fake::loop(LEFT_MS);
    link_control::requestShutter(); // and a photo of its own after that
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
}

// Down for 0.8 s, and 2 s from the up to the leave. The outcome, for the sound and the LED, comes with the up.
void test_the_times_of_a_photo()
{
    connect();
    fake::loop(200);
    link_control::requestShutter();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::shutterWrites.size() >= 3; }, 5000)); // 04 written
    fake::loop(700);
    TEST_ASSERT_EQUAL(3, fake::shutterWrites.size()); // not up yet
    fake::loop(200);
    TEST_ASSERT_EQUAL(4, fake::shutterWrites.size()); // 05
    fake::loop(100);
    TEST_ASSERT_TRUE(shutter::takeOutcome() == Outcome::Accepted);
    fake::loop(1700);
    TEST_ASSERT_EQUAL(4, fake::shutterWrites.size()); // still entered
    fake::loop(400);
    TEST_ASSERT_EQUAL(5, fake::shutterWrites.size()); // left
    expectWrites({0x01, 0x02, 0x04, 0x05, 0x03});
}

// A location that falls due while the shutter is down, or before the card leaves, goes out then.
void test_locations_go_on_during_a_photo()
{
    for (const fake::Dialect dialect : {fake::Dialect::Newer, fake::Dialect::Older}) {
        for (const uint32_t after : {2600u, 3500u, 4400u}) { // 5 s after the last one: before the leave, and while down
            fake::reset();
            fake::updates = link_policy::Updates::Frequent;
            connect(dialect);
            const char *const location = dialect == fake::Dialect::Newer ? "write 0022" : "write 0050";
            const int first = fake::askedCount(location);
            for (int i = 0; i < 1000 && fake::askedCount(location) == first; i++)
                fake::loop(fake::LOOP_STEP_MS);
            TEST_ASSERT_TRUE(fake::askedCount(location) > first);
            fake::loop(after);
            const int before = fake::askedCount(location);
            link_control::requestShutter();
            TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
            TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::shutterWrites.back() == 0x03; }, 5000));
            TEST_ASSERT_TRUE_MESSAGE(fake::askedCount(location) > before, "a location during the photo");
            TEST_ASSERT_TRUE(linkConnected());
        }
    }
}

// What each command took, from the first one, on one line that the card's log does not keep. The camera answers
// after 50 ms; the loop step of 10 ms adds to each time.
void test_the_times_are_logged_live_only()
{
    connect();
    fake::loop(200);
    link_control::requestShutter(); // finds the shutter
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
    fake::loop(LEFT_MS);
    fake::answerMs = 50;
    fake::clearLog();
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Accepted);
    fake::loop(LEFT_MS);
    unsigned long sent[5] = {}, took[5] = {}, command[5] = {};
    const std::string line = fake::lineWith("shutter: 01 +");
    TEST_ASSERT_EQUAL_MESSAGE(15,
                              sscanf(line.c_str(),
                                     "shutter: %lx +%lu ms (%lu), %lx +%lu ms (%lu), %lx +%lu ms (%lu), %lx +%lu ms "
                                     "(%lu), %lx +%lu ms (%lu)",
                                     &command[0], &sent[0], &took[0], &command[1], &sent[1], &took[1], &command[2],
                                     &sent[2], &took[2], &command[3], &sent[3], &took[3], &command[4], &sent[4],
                                     &took[4]),
                              line.c_str());
    const unsigned long commands[] = {0x01, 0x02, 0x04, 0x05, 0x03};
    for (int i = 0; i < 5; i++) {
        TEST_ASSERT_EQUAL_HEX(commands[i], command[i]);
        TEST_ASSERT_TRUE_MESSAGE(took[i] >= 50 && took[i] <= 80, "each takes the answer's time");
    }
    TEST_ASSERT_EQUAL(0, sent[0]);
    TEST_ASSERT_TRUE(sent[1] >= 50 && sent[1] <= 90);
    TEST_ASSERT_TRUE(sent[2] > sent[1] && sent[2] <= sent[1] + 90);
    TEST_ASSERT_TRUE(sent[3] >= sent[2] + 800 && sent[3] <= sent[2] + 900);   // the down
    TEST_ASSERT_TRUE(sent[4] >= sent[3] + 2000 && sent[4] <= sent[3] + 2150); // the leave
    TEST_ASSERT_FALSE(fake::kept("shutter: 01 +0 ms ("));

    fake::reset(); // a photo that fails has the times as far as it came
    connect();
    fake::loop(200);
    fake::camera.shutterAnswers[1] = 0xFF; // no answer to 02
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome() == Outcome::Refused);
    fake::loop(LEFT_MS);
    TEST_ASSERT_EQUAL(1, fake::loggedCount("shutter: 01 +0 ms ("));
    TEST_ASSERT_TRUE(fake::logged("02 +"));
    TEST_ASSERT_FALSE(fake::logged("04 +"));
    TEST_ASSERT_TRUE(fake::logged("03 +")); // left
}

// The shutter's characteristics one in an answer, each 1.8 s after its request (a camera at the edge of its
// range): the photo is taken and the connection stays.
void test_shutter_gives_each_answer_of_its_characteristic_search_its_own_time_limit()
{
    connect();
    fake::loop(200);
    fake::camera.shutterInParts = true;
    fake::answerMs = 1800;
    link_control::requestShutter();
    TEST_ASSERT_TRUE(waitForOutcome(30000) == Outcome::Accepted);
    TEST_ASSERT_TRUE(linkConnected());
    TEST_ASSERT_GREATER_THAN(camera_link::REQUEST_TIMEOUT_MS,
                             fake::askedCount("shutter characteristics") * fake::answerMs);
}

void runShutterTests()
{
    RUN_TEST(test_shutter_gives_each_answer_of_its_characteristic_search_its_own_time_limit);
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
    RUN_TEST(test_a_camera_without_the_shutter_is_not_supported);
    RUN_TEST(test_each_dialect_uses_its_own_shutter);
    RUN_TEST(test_the_refusal_names_the_command);
    RUN_TEST(test_the_end_of_the_connection_names_the_command);
    RUN_TEST(test_a_refused_enter_is_a_refusal);
    RUN_TEST(test_a_refused_second_enter_is_a_refusal);
    RUN_TEST(test_a_camera_that_does_not_answer_the_enter);
    RUN_TEST(test_a_refused_shutter_press_ends_the_photo);
    RUN_TEST(test_a_camera_that_stops_answering_ends_the_connection);
    RUN_TEST(test_a_disconnect_during_a_photo_resets_everything);
    RUN_TEST(test_a_request_without_a_connection_is_refused);
    RUN_TEST(test_answers_are_enabled_when_the_camera_asks_for_that);
    RUN_TEST(test_a_write_the_softdevice_refuses_ends_the_photo);
    RUN_TEST(test_a_double_click_during_the_press_is_ignored);
    RUN_TEST(test_a_double_click_before_the_leave_takes_another_photo_at_once);
    RUN_TEST(test_five_photos_in_a_row);
    RUN_TEST(test_double_clicks_before_the_press);
    RUN_TEST(test_a_refused_press_after_a_photo_leaves);
    RUN_TEST(test_the_times_of_a_photo);
    RUN_TEST(test_locations_go_on_during_a_photo);
    RUN_TEST(test_the_times_are_logged_live_only);
}
