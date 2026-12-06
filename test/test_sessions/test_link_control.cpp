// link_control, the normal work with the paired camera, against the fake camera (fake.h).
#include <unity.h>

#include <ble_hci.h>

#include "fake.h"
#include "gps.h"
#include "link_control.h"

using link_control::State;

namespace {

bool linkConnected()
{
    return link_control::state() == State::Connected;
}

// GUIDE.md, "Normal use": after a long standby or the rare search the camera gets a position about 25-35 s after it
// is switched on (the slow scan hears it, the GPS wakes from Backup).
constexpr uint32_t AFTER_A_LONG_BREAK_MS = 35000;

bool linkPausing()
{
    return link_control::state() == State::Pausing;
}

// 'link on' with the paired camera switched on next to the card and a GPS fix: connected.
void connectLink(uint8_t dialect = pairing_record::DIALECT_NEWER)
{
    fake::pairCamera(dialect);
    fake::gpsFix = true;
    fake::advertise(lumix::STATE_ON);
    link_control::start();
    TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, 10000));
}

// The camera ends the connection; the link pauses and connects again (the camera stays on).
void endAndReconnect(uint8_t reason)
{
    fake::endConnection(reason);
    TEST_ASSERT_TRUE(fake::loopUntil(linkPausing, 1000));
    TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, 70000));
}

// The older dialect: connected once the camera has taken the card (a line each time).
constexpr const char *OLDER_CONNECTED = "link: connected to camera 123456789a (older dialect)";
int olderConnectionsBefore = 0;

bool olderConnectedAgain()
{
    return fake::loggedCount(OLDER_CONNECTED) > olderConnectionsBefore;
}

void connectOlderLink()
{
    fake::camera.dialect = fake::Dialect::Older;
    fake::pairCamera(pairing_record::DIALECT_OLDER);
    fake::gpsFix = true;
    fake::advertise(lumix::STATE_ON);
    olderConnectionsBefore = 0;
    link_control::start();
    TEST_ASSERT_TRUE(fake::loopUntil(olderConnectedAgain, 10000));
}

void endAndReconnectOlder(uint8_t reason)
{
    olderConnectionsBefore = fake::loggedCount(OLDER_CONNECTED);
    fake::endConnection(reason);
    TEST_ASSERT_TRUE(fake::loopUntil(linkPausing, 1000));
    TEST_ASSERT_TRUE(fake::loopUntil(olderConnectedAgain, 90000));
}

} // namespace

void test_link_connects_and_sends_the_first_location()
{
    connectLink();
    fake::loop(100);
    TEST_ASSERT_TRUE(fake::logged("link: first location sent to camera 123456789a"));
    TEST_ASSERT_EQUAL(1, fake::askedCount("write 001c")); // GPS mode
    TEST_ASSERT_TRUE(fake::askedCount("write 0022") >= 1); // a location
}

void test_link_finds_a_cccd_in_a_later_answer()
{
    fake::camera.descriptors = fake::Descriptors::CccdInSecondAnswer;
    fake::requestMs = 1; // time passes while the card works through an answer
    fake::answerMs = fake::LOOP_STEP_MS; // the next answer comes in a later loop step
    connectLink();
    TEST_ASSERT_EQUAL(1, fake::askedCount("descriptors 001f"));
    TEST_ASSERT_EQUAL(1, fake::askedCount("descriptors 0020"));
    TEST_ASSERT_EQUAL(1, fake::askedCount("write 0020")); // notifications on
    TEST_ASSERT_FALSE(fake::logged("no answer in time"));
}

// The camera needs the time when the card introduces itself: the link waits, with the camera on next to it, for the
// GPS's first fix after it was switched on, and connects once it has it.
void test_link_waits_for_gps_time_before_connecting()
{
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    fake::gpsFix = true;
    fake::advertise(lumix::STATE_ON);
    link_control::start();
    fake::loop(fake::FIX_AFTER_ON_MS - 1000);
    TEST_ASSERT_TRUE(fake::logged("link: waiting for GPS time - the camera needs it when the card introduces itself"));
    TEST_ASSERT_EQUAL(0, fake::askedCount("connect"));
    fake::waitForFix();
    TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, 2000));
}

void test_link_pauses_5_s_after_every_switch_off()
{
    connectLink();
    for (int i = 0; i < 3; i++)
        endAndReconnect(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    TEST_ASSERT_EQUAL(3, fake::loggedCount("looking again in 5 s"));
}

void test_link_keeps_the_scan_lines_of_its_connection_attempts_out_of_the_history()
{
    connectLink();
    for (int i = 0; i < 3; i++)
        endAndReconnect(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    TEST_ASSERT_EQUAL(0, fake::keptScanLines);
}

constexpr const char *SLOWED = "the last connection did not end by the camera's own close";

bool linkSearching()
{
    return link_control::state() == State::Searching || link_control::state() == State::Pausing;
}

// After a connection that ended badly the next uses the normal timing (link_policy::RateGuard); 'link off'
// and 'link on' start afresh.
void test_link_on_starts_the_rate_guard_afresh()
{
    fake::updates = link_policy::Updates::Frequent;
    connectLink();
    endAndReconnect(BLE_HCI_CONNECTION_TIMEOUT);
    TEST_ASSERT_EQUAL(1, fake::loggedCount(SLOWED));
    fake::endConnection(BLE_HCI_CONNECTION_TIMEOUT);
    TEST_ASSERT_TRUE(fake::loopUntil(linkSearching, 1000));
    link_control::stop(false);
    link_control::start();
    TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, 10000));
    TEST_ASSERT_EQUAL(1, fake::loggedCount(SLOWED));
}

void test_link_pauses_longer_after_each_lost_connection()
{
    connectLink();
    for (int i = 0; i < 3; i++)
        endAndReconnect(BLE_HCI_CONNECTION_TIMEOUT);
    TEST_ASSERT_EQUAL(1, fake::loggedCount("looking again in 5 s"));
    TEST_ASSERT_EQUAL(1, fake::loggedCount("looking again in 15 s"));
    TEST_ASSERT_EQUAL(1, fake::loggedCount("looking again in 60 s"));
    fake::loop(61000); // a connection that lasted starts the pauses again
    endAndReconnect(BLE_HCI_CONNECTION_TIMEOUT);
    TEST_ASSERT_EQUAL(2, fake::loggedCount("looking again in 5 s"));
}

void test_link_tries_a_link_not_established_again_after_1_s_once()
{
    fake::camera.answer = fake::Answer::NotEstablished;
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    fake::gpsFix = true;
    fake::advertise(lumix::STATE_ON);
    link_control::start();
    fake::waitForFix();
    fake::loop(500);
    TEST_ASSERT_TRUE(fake::logged("not established - trying again in 1 s"));
    fake::loop(1500);
    TEST_ASSERT_EQUAL(2, fake::askedCount("connect"));
    TEST_ASSERT_EQUAL(1, fake::loggedCount("looking again in 5 s"));
}

void test_link_stops_when_the_camera_refuses_the_time()
{
    fake::camera.refuse = {fake::Request::Write, fake::TIME};
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    fake::gpsFix = true;
    fake::advertise(lumix::STATE_ON);
    link_control::start();
    fake::waitForFix();
    fake::loop(1000);
    TEST_ASSERT_TRUE(link_control::state() == State::Stopped);
    TEST_ASSERT_TRUE(fake::logged("refused the card"));
    TEST_ASSERT_FALSE(fake::linkUp());
}

void test_link_scans_rarely_when_the_camera_is_away()
{
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    fake::gpsFix = true;
    link_control::start();
    fake::loop(link_policy::RARE_AFTER_MS + 1000);
    TEST_ASSERT_EQUAL(2000, fake::scanIntervalMs);
    TEST_ASSERT_FALSE(fake::gpsOn);
    TEST_ASSERT_TRUE(link_control::activity() == link_control::Activity::Rare);
}

void test_link_stop_closes_the_connection()
{
    connectLink();
    link_control::stop(false);
    TEST_ASSERT_FALSE(fake::linkUp());
    TEST_ASSERT_FALSE(fake::scanning);
    TEST_ASSERT_FALSE(fake::gpsOn);
}

// The older dialect sends the locations as the newer: by the chosen timing, with the rate guard, and
// without a fix says so once.
void test_older_link_sends_locations_by_the_normal_timing()
{
    connectOlderLink();
    TEST_ASSERT_EQUAL(2, fake::askedCount("write 004c")); // the time twice, as in the newer dialect
    fake::loop(30000);
    TEST_ASSERT_EQUAL(2, fake::askedCount("write 0050")); // at once and after 25 s
}

void test_older_link_sends_locations_by_the_frequent_timing()
{
    fake::updates = link_policy::Updates::Frequent;
    connectOlderLink();
    fake::loop(11000);
    TEST_ASSERT_EQUAL(3, fake::askedCount("write 0050")); // at once, after 5 s and after 10 s
}

void test_older_link_slows_down_when_the_camera_answers_late()
{
    fake::updates = link_policy::Updates::Frequent;
    connectOlderLink();
    fake::answerMs = link_policy::LATE_ANSWER_MS + 100;
    fake::loop(30000);
    TEST_ASSERT_TRUE(fake::logged("normal timing until the end of this connection"));
    TEST_ASSERT_EQUAL(link_policy::Updates::Normal, link_control::updatesNow());
}

void test_older_link_without_a_fix_says_so_once()
{
    connectOlderLink();
    fake::loop(100);
    fake::gpsFix = false;
    fake::loop(30000);
    TEST_ASSERT_EQUAL(1, fake::loggedCount("no GPS fix - locations paused"));
    TEST_ASSERT_TRUE(linkConnected());
}

// The link sounds every connection and its end, in both dialects.
void test_link_sounds_each_connection_and_its_end_in_both_dialects()
{
    connectLink();
    endAndReconnect(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    TEST_ASSERT_EQUAL(2, fake::connectedSounds);
    TEST_ASSERT_EQUAL(1, fake::disconnectedSounds);

    fake::reset();
    connectOlderLink();
    endAndReconnectOlder(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    TEST_ASSERT_EQUAL(2, fake::connectedSounds);
    TEST_ASSERT_EQUAL(1, fake::disconnectedSounds);
}

void test_older_link_pauses_5_s_after_every_switch_off()
{
    connectOlderLink();
    for (int i = 0; i < 3; i++)
        endAndReconnectOlder(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    TEST_ASSERT_EQUAL(3, fake::loggedCount("looking again in 5 s"));
}

void test_older_link_pauses_longer_after_each_lost_connection()
{
    connectOlderLink();
    for (int i = 0; i < 3; i++)
        endAndReconnectOlder(BLE_HCI_CONNECTION_TIMEOUT);
    TEST_ASSERT_EQUAL(1, fake::loggedCount("looking again in 5 s"));
    TEST_ASSERT_EQUAL(1, fake::loggedCount("looking again in 15 s"));
    TEST_ASSERT_EQUAL(1, fake::loggedCount("looking again in 60 s"));
}

void test_older_link_tries_a_link_not_established_again_after_1_s_once()
{
    fake::camera.dialect = fake::Dialect::Older;
    fake::camera.answer = fake::Answer::NotEstablished;
    fake::pairCamera(pairing_record::DIALECT_OLDER);
    fake::gpsFix = true;
    fake::advertise(lumix::STATE_ON);
    link_control::start();
    fake::waitForFix();
    fake::loop(500);
    TEST_ASSERT_TRUE(fake::logged("not established - trying again in 1 s"));
    fake::loop(1500);
    TEST_ASSERT_EQUAL(2, fake::askedCount("connect"));
    TEST_ASSERT_EQUAL(1, fake::loggedCount("looking again in 5 s"));
}

void test_link_ends_a_connection_whose_disconnect_was_lost()
{
    connectLink();
    fake::loop(100);
    fake::gpsFix = false; // no locations: no time limit would end the connection
    fake::loseNextEvent();
    fake::endConnection(BLE_HCI_CONNECTION_TIMEOUT);
    TEST_ASSERT_TRUE(fake::loopUntil(linkPausing, 1000));
    TEST_ASSERT_TRUE(fake::logged("the connection ended without its event"));
}

void test_older_link_ends_a_connection_whose_disconnect_was_lost()
{
    connectOlderLink();
    fake::loop(100);
    fake::gpsFix = false;
    fake::loseNextEvent();
    fake::endConnection(BLE_HCI_CONNECTION_TIMEOUT);
    TEST_ASSERT_TRUE(fake::loopUntil(linkPausing, 1000));
    TEST_ASSERT_TRUE(fake::logged("the connection ended without its event"));
}

bool linkStopped()
{
    return link_control::state() == State::Stopped;
}

void test_older_link_stops_after_three_connections_without_01()
{
    fake::camera.dialect = fake::Dialect::Older;
    fake::camera.knowsCard = false;
    fake::pairCamera(pairing_record::DIALECT_OLDER);
    fake::gpsFix = true;
    fake::advertise(lumix::STATE_ON);
    link_control::start();
    TEST_ASSERT_TRUE(fake::loopUntil(linkStopped, 120000));
    TEST_ASSERT_EQUAL(3, fake::loggedCount("no 01 from the camera in 15 s"));
    TEST_ASSERT_TRUE(fake::logged("link: 3 connections in a row ended without camera 123456789a taking the card "
                                  "(last: no 01 from the camera in 15 s)"));
    TEST_ASSERT_FALSE(fake::linkUp());
}

// Two connections without 01, then one in which the camera takes the card but not its first location, then one
// more without 01: the camera has taken the card since the first two, so the link goes on.
void test_older_link_counts_connections_without_01_from_the_last_one_the_camera_took_the_card_in()
{
    fake::camera.dialect = fake::Dialect::Older;
    fake::camera.knowsCard = false;
    fake::pairCamera(pairing_record::DIALECT_OLDER);
    fake::gpsFix = true;
    fake::advertise(lumix::STATE_ON);
    link_control::start();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::loggedCount("no 01 from the camera in 15 s") == 2; }, 120000));
    fake::camera.knowsCard = true;
    fake::camera.silent = {fake::Request::Write, fake::OLDER_LOCATION};
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::logged("location: no answer in time"); }, 120000));
    TEST_ASSERT_TRUE(fake::logged(OLDER_CONNECTED));
    fake::camera.knowsCard = false;
    fake::camera.silent = {};
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::loggedCount("no 01 from the camera in 15 s") == 3; }, 200000));
    fake::loop(1000);
    TEST_ASSERT_FALSE(linkStopped());
}

int refusals()
{
    return fake::loggedCount("time: refused (GATT 0x0103)");
}

bool twoRefusals()
{
    return refusals() >= 2;
}

void test_older_link_counts_refusals_only_in_a_row()
{
    fake::camera.dialect = fake::Dialect::Older;
    fake::camera.refuse = {fake::Request::Write, fake::OLDER_TIME};
    fake::pairCamera(pairing_record::DIALECT_OLDER);
    fake::gpsFix = true;
    fake::advertise(lumix::STATE_ON);
    link_control::start();
    TEST_ASSERT_TRUE(fake::loopUntil(twoRefusals, 70000));
    TEST_ASSERT_FALSE(linkStopped());

    fake::camera.refuse = {}; // the camera takes the card and a location: the count starts again
    olderConnectionsBefore = 0;
    TEST_ASSERT_TRUE(fake::loopUntil(olderConnectedAgain, 70000));
    fake::loop(1000);
    TEST_ASSERT_TRUE(fake::askedCount("write 0050") >= 1);

    fake::camera.refuse = {fake::Request::Write, fake::OLDER_TIME};
    fake::clearLog();
    fake::endConnection(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    TEST_ASSERT_TRUE(fake::loopUntil(twoRefusals, 70000));
    TEST_ASSERT_FALSE(linkStopped());
    TEST_ASSERT_TRUE(fake::loopUntil(linkStopped, 70000)); // the third in a row
}

void startLink(uint8_t dialect = pairing_record::DIALECT_NEWER)
{
    fake::pairCamera(dialect);
    fake::gpsFix = true;
    fake::advertise(lumix::STATE_ON);
    link_control::start();
    fake::waitForFix();
}

// The time zone file was damaged (tz_store): the camera's clock is left alone, in both dialects, as with the clock
// off; the camera still takes the card and its locations.
void test_link_leaves_the_clock_alone_while_the_time_zone_is_lost()
{
    for (const bool newer : {true, false}) {
        fake::reset();
        fake::zoneLost = true;
        if (newer)
            connectLink();
        else
            connectOlderLink();
        fake::loop(30000);
        TEST_ASSERT_TRUE(linkConnected());
        TEST_ASSERT_EQUAL(0, fake::askedCount(newer ? "write 001a" : "write 004c"));
        TEST_ASSERT_TRUE(fake::askedCount(newer ? "write 0022" : "write 0050") > 0);
    }
}

void test_link_begins_by_itself_only_when_a_camera_is_paired()
{
    link_control::begin();
    TEST_ASSERT_FALSE(link_control::active());
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    link_control::begin();
    TEST_ASSERT_TRUE(link_control::active());
    TEST_ASSERT_TRUE(fake::gpsOn);
}

void test_link_sends_the_position_and_the_time_of_this_moment()
{
    for (const uint8_t dialect : {pairing_record::DIALECT_NEWER, pairing_record::DIALECT_OLDER}) {
        fake::reset();
        if (dialect == pairing_record::DIALECT_NEWER)
            connectLink();
        else
            connectOlderLink();
        fake::loop(50);
        const std::vector<uint8_t> sent =
            fake::written(dialect == pairing_record::DIALECT_NEWER ? fake::LOCATION : fake::OLDER_LOCATION);
        int64_t utcNow = 0;
        TEST_ASSERT_TRUE(gps::utcNow(&utcNow));
        uint8_t expected[lumix::LOCATION_LENGTH];
        lumix::locationData(utcNow, 546000000, 190000000, 100, expected); // the position of fake_hardware.cpp
        TEST_ASSERT_EQUAL(sizeof(expected), sent.size());
        TEST_ASSERT_EQUAL_HEX8_ARRAY(expected + 1, sent.data() + 1, sizeof(expected) - 1);
        TEST_ASSERT_UINT8_WITHIN(1, expected[0], sent[0]); // the second may have changed meanwhile
    }
}

// The S5II sends 02 on its GPS notify about 2 s before it is switched off (docs/PROTOCOL.md): no location after it,
// also when the next one falls due. As on the S5II with Frequent updates: the 02 4.4 s after a location, the end 2.2 s
// A camera that takes the card but refuses every location: the link stays connected, so the first refusal of the
// connection goes into the history ('log', Copy log); the others only to the console.
void test_link_keeps_the_first_refused_location_of_a_connection()
{
    fake::camera.refuse = {fake::Request::Write, fake::LOCATION};
    connectLink();
    fake::loop(120000);
    TEST_ASSERT_TRUE(linkConnected());
    TEST_ASSERT_TRUE(fake::loggedCount("link: location refused") > 1);
    TEST_ASSERT_EQUAL(1, fake::keptCount("link: location refused (GATT 0x0103)"));
    endAndReconnect(BLE_HCI_CONNECTION_TIMEOUT);
    fake::loop(60000);
    TEST_ASSERT_EQUAL(2, fake::keptCount("link: location refused (GATT 0x0103)"));
}

// The 256 lines that 'log' keeps (and Copy log copies) are for events: over a switch-off and on of the camera the
// scan's sightings, the connection's parameters and the S5II's missing CCCD go to the console only.
void test_link_keeps_only_its_events_in_the_history_over_a_camera_off_and_on()
{
    connectLink();
    fake::loop(1000);
    fake::advertise(lumix::STATE_STANDBY);
    fake::endConnection(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    fake::loop(30000);
    fake::advertise(lumix::STATE_ON);
    TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, 30000));
    fake::loop(1000);
    TEST_ASSERT_TRUE(fake::kept("link: connected to camera"));
    TEST_ASSERT_TRUE(fake::logged("scan: camera 123456789a changed: on (00)"));
    TEST_ASSERT_FALSE(fake::kept("scan: camera"));
    TEST_ASSERT_FALSE(fake::kept("camera: connection interval"));
    TEST_ASSERT_FALSE(fake::kept("no CCCD"));
}

// A 5 s loss of the fix between two locations (Normal: every 25 s), as under trees: nothing was due meanwhile, so
// nothing goes into the history.
void test_link_keeps_no_line_for_a_short_fix_loss_between_locations()
{
    connectLink();
    fake::loop(1000);
    fake::gpsFix = false;
    fake::loop(5000);
    fake::gpsFix = true;
    fake::loop(1000);
    TEST_ASSERT_FALSE(fake::logged("no GPS fix"));
}

// later.
void test_link_sends_no_location_to_a_camera_switching_off()
{
    fake::updates = link_policy::Updates::Frequent;
    connectLink();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::askedCount("write 0022") > 1; }, 10000));
    fake::loop(4400);
    const int before = fake::askedCount("write 0022");
    fake::notify(fake::GPS_NOTIFY, lumix::SWITCHING_OFF);
    fake::loop(2200);
    TEST_ASSERT_EQUAL(before, fake::askedCount("write 0022"));
    TEST_ASSERT_TRUE(fake::logged("link: the camera is switching off"));
}

void test_link_answers_the_camera_asking_for_a_location()
{
    connectLink();
    fake::loop(6000); // past the shortest gap, long before the period
    TEST_ASSERT_EQUAL(1, fake::askedCount("write 0022"));
    fake::notify(fake::GPS_NOTIFY, 0x01);
    fake::loop(1000);
    TEST_ASSERT_EQUAL(2, fake::askedCount("write 0022"));
    fake::loop(10000); // answered: not asked for again
    TEST_ASSERT_EQUAL(2, fake::askedCount("write 0022"));
    fake::notify(fake::LOCATION, 0x01); // another characteristic's notification asks for nothing
    fake::loop(1000);
    TEST_ASSERT_EQUAL(2, fake::askedCount("write 0022"));
}

void test_link_waits_in_standby_and_connects_when_the_camera_is_on_again()
{
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    fake::gpsFix = true;
    fake::advertise(lumix::STATE_STANDBY);
    link_control::start();
    fake::loop(1000);
    TEST_ASSERT_TRUE(link_control::activity() == link_control::Activity::Standby);
    TEST_ASSERT_EQUAL(1000, fake::scanIntervalMs);
    TEST_ASSERT_TRUE(fake::gpsOn); // the fix is there when the camera wakes
    fake::loop(link_policy::LONG_STANDBY_AFTER_MS - 10000);
    TEST_ASSERT_EQUAL(1000, fake::scanIntervalMs);
    fake::loop(10000);
    TEST_ASSERT_TRUE(link_control::activity() == link_control::Activity::LongStandby);
    TEST_ASSERT_EQUAL(10000, fake::scanIntervalMs);
    TEST_ASSERT_FALSE(fake::gpsOn);
    TEST_ASSERT_EQUAL(0, fake::askedCount("connect")); // connecting would wake the camera
    fake::advertise(lumix::STATE_ON);
    TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, AFTER_A_LONG_BREAK_MS));
    TEST_ASSERT_EQUAL(100, fake::scanIntervalMs);
    TEST_ASSERT_TRUE(fake::gpsOn);
}

void test_link_comes_back_from_the_rare_search()
{
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    fake::gpsFix = true;
    link_control::start();
    fake::loop(link_policy::RARE_AFTER_MS + 1000);
    TEST_ASSERT_FALSE(fake::gpsOn);
    fake::advertise(lumix::STATE_ON);
    TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, AFTER_A_LONG_BREAK_MS));
    TEST_ASSERT_EQUAL(100, fake::scanIntervalMs);
    TEST_ASSERT_TRUE(fake::gpsOn);
}

// The camera was there until the connection was lost: the card looks for it as usual, not rarely.
void test_link_searches_normally_after_a_long_connection()
{
    connectLink();
    fake::loop(link_policy::RARE_AFTER_MS + 60000);
    fake::stopAdvertising();
    fake::endConnection(BLE_HCI_CONNECTION_TIMEOUT);
    fake::loop(60000);
    TEST_ASSERT_EQUAL(100, fake::scanIntervalMs);
    TEST_ASSERT_TRUE(fake::gpsOn);
    fake::loop(link_policy::RARE_AFTER_MS);
    TEST_ASSERT_EQUAL(2000, fake::scanIntervalMs);
}

void test_link_leaves_other_cameras_alone()
{
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    fake::gpsFix = true;
    fake::advertiseOther(lumix::STATE_ON);
    link_control::start();
    fake::loop(link_policy::RARE_AFTER_MS + 1000);
    TEST_ASSERT_EQUAL(0, fake::askedCount("connect"));
    TEST_ASSERT_TRUE(link_control::activity() == link_control::Activity::Rare); // not taken for the paired one
    fake::advertise(lumix::STATE_ON);
    TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, AFTER_A_LONG_BREAK_MS));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(fake::SERIAL, fake::connectedTo.camera.serial, lumix::SERIAL_LENGTH);
    TEST_ASSERT_FALSE(fake::scanning); // the radio is the connection's
}

// No answer in a step of the link, or a request the SoftDevice does not make: the connection is closed and the link
// pauses, instead of waiting for nothing.
void test_link_ends_a_connection_that_stops_answering()
{
    struct Case {
        fake::Descriptors descriptors;
        fake::Step at;
        const char *silentText;
        const char *deniedText;
    };
    const Case CASES[] = {
        {fake::Descriptors::NoCccd, {fake::Request::Write, fake::GPS_MODE, ""}, "GPS mode: no answer in time",
         "GPS mode: write refused by the SoftDevice"},
        {fake::Descriptors::NoCccd, {fake::Request::Descriptors, 0, ""}, "notifications: no answer in time",
         "notifications: descriptor search refused"},
        {fake::Descriptors::Cccd, {fake::Request::Write, 0x001F, ""}, "notifications: no answer in time",
         "notifications: write refused by the SoftDevice"},
        {fake::Descriptors::NoCccd, {fake::Request::Write, fake::LOCATION, ""}, "location: no answer in time",
         "location: write refused by the SoftDevice"},
    };
    for (const Case &one : CASES) {
        for (const bool denied : {false, true}) {
            fake::reset();
            fake::camera.descriptors = one.descriptors;
            (denied ? fake::camera.deny : fake::camera.silent) = {one.at.request, one.at.handle};
            startLink();
            TEST_ASSERT_TRUE_MESSAGE(fake::loopUntil(linkPausing, 8000), one.silentText);
            TEST_ASSERT_TRUE_MESSAGE(fake::logged(denied ? one.deniedText : one.silentText), one.silentText);
            if (!denied) // connected, and the end of it
                TEST_ASSERT_EQUAL_MESSAGE(fake::connectedSounds, fake::disconnectedSounds, one.silentText);
            TEST_ASSERT_FALSE(fake::connectionWanted());
            fake::camera.deny = fake::camera.silent = {};
            TEST_ASSERT_TRUE_MESSAGE(fake::loopUntil(linkConnected, 10000), one.silentText);
        }
    }
    fake::reset();
    connectLink();
    fake::gattTimeout();
    TEST_ASSERT_TRUE(fake::loopUntil(linkPausing, 1000));
    TEST_ASSERT_TRUE(fake::logged("no ATT answer for 30 s"));
    TEST_ASSERT_FALSE(fake::connectionWanted());
}

// While the link is set up too, a connection gone with its event lost ends at once, not at the time limit.
void test_link_ends_a_setup_whose_disconnect_was_lost()
{
    fake::camera.silent = {fake::Request::Write, fake::GPS_MODE};
    startLink();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::askedCount("write 001c") == 1; }, 5000));
    fake::loseNextEvent();
    fake::endConnection(BLE_HCI_CONNECTION_TIMEOUT);
    TEST_ASSERT_TRUE(fake::loopUntil(linkPausing, 1000));
    TEST_ASSERT_TRUE(fake::logged("the connection ended without its event"));
}

// The camera's notifications: indications are enabled as such, a refusal does not end the link, none are not enabled.
void test_link_enables_what_the_camera_offers()
{
    fake::camera.descriptors = fake::Descriptors::Cccd;
    fake::camera.gpsNotify = camera_link::PROPERTY_INDICATE;
    connectLink();
    TEST_ASSERT_TRUE(fake::written(0x001F) == (std::vector<uint8_t>{0x02, 0x00}));
    fake::reset();
    fake::camera.descriptors = fake::Descriptors::Cccd;
    connectLink();
    TEST_ASSERT_TRUE(fake::written(0x001F) == (std::vector<uint8_t>{0x01, 0x00}));
    fake::reset();
    fake::camera.descriptors = fake::Descriptors::Cccd;
    fake::camera.refuse = {fake::Request::Write, 0x001F};
    connectLink();
    fake::loop(100);
    TEST_ASSERT_TRUE(fake::askedCount("write 0022") >= 1);
    fake::reset();
    fake::camera.gpsNotify = camera_link::PROPERTY_READ;
    connectLink();
    TEST_ASSERT_EQUAL(0, fake::askedCount("descriptors 001f"));
    fake::loop(100);
    TEST_ASSERT_TRUE(fake::askedCount("write 0022") >= 1);
}

// A refusal of the GPS mode or the first location means an unknown card only with the clock off.
void test_link_judges_a_refused_gps_mode_and_first_location_by_the_clock()
{
    for (const uint16_t handle : {fake::GPS_MODE, fake::LOCATION}) {
        for (const bool clockOn : {true, false}) {
            fake::reset();
            fake::clockOn = clockOn;
            fake::camera.refuse = {fake::Request::Write, handle};
            startLink();
            fake::loop(3000);
            TEST_ASSERT_EQUAL(!clockOn, linkStopped());
            TEST_ASSERT_EQUAL(clockOn, linkConnected());
            TEST_ASSERT_EQUAL(clockOn, fake::connectionWanted());
            TEST_ASSERT_EQUAL(clockOn ? 0 : 1, fake::refuseSounds);
        }
    }
}

// Once the camera has refused the card: no GPS and no connection, only a scan for the camera's switch-off and on
// (06, then 00), once the refused connection has closed: 100 ms every 1 s for its first 20 min, as a standby, so that
// a switch-off of a minute is heard (the S5II's 06 comes every 1.3 s or so), then every 10 s. A camera that stays on
// meanwhile never starts it again; 'link on' does.
void test_link_only_watches_after_a_refusal_until_link_on()
{
    fake::camera.refuse = {fake::Request::Write, fake::TIME};
    startLink();
    TEST_ASSERT_TRUE(fake::loopUntil(linkStopped, 5000));
    TEST_ASSERT_FALSE(fake::gpsOn);
    TEST_ASSERT_EQUAL(1, fake::refuseSounds);
    for (int step = 0; step < 1000 && fake::linkUp(); step++) {
        TEST_ASSERT_FALSE(fake::scanning);
        fake::loop(10);
    }
    fake::loop(120000);
    TEST_ASSERT_TRUE(fake::scanning);
    TEST_ASSERT_EQUAL(1000, fake::scanIntervalMs);
    TEST_ASSERT_EQUAL(100, fake::scanWindowMs);
    fake::loop(link_policy::LONG_STANDBY_AFTER_MS);
    TEST_ASSERT_EQUAL(10000, fake::scanIntervalMs);
    fake::loop(10 * 60000);
    TEST_ASSERT_EQUAL(1, fake::askedCount("connect")); // the camera on all the time: 32 min
    TEST_ASSERT_TRUE(linkStopped());
    fake::camera.refuse = {};
    link_control::start();
    TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, 10000));
}

// The S5II ends the connection itself (HCI 0x13) at the time write when the card was deleted from its list (in
// its menu). The third such connection in a row stops the link as a refusal does; while the camera stays on nothing
// more happens, and switching it off and on (06, then 00) starts the link again.
void test_link_stops_after_three_closes_at_the_time_and_starts_again_after_a_switch_off_and_on()
{
    fake::camera.disconnectAt = {fake::Request::Write, fake::TIME};
    startLink();
    TEST_ASSERT_TRUE(fake::loopUntil(linkStopped, 120000));
    TEST_ASSERT_EQUAL(3, fake::askedCount("connect"));
    TEST_ASSERT_TRUE(fake::logged("3 connections in a row ended without camera 123456789a taking the card "
                                  "(last: time: the camera disconnected (HCI 0x13))"));
    TEST_ASSERT_EQUAL(1, fake::refuseSounds);
    TEST_ASSERT_FALSE(fake::gpsOn);
    fake::loop(600000);
    TEST_ASSERT_EQUAL(3, fake::askedCount("connect"));
    fake::advertise(lumix::STATE_STANDBY); // switched off for 20 s
    fake::loop(20000);
    TEST_ASSERT_TRUE(linkStopped());
    fake::advertise(lumix::STATE_ON);
    TEST_ASSERT_TRUE(fake::loopUntil(linkSearching, 30000));
    TEST_ASSERT_TRUE(fake::logged("link: camera 123456789a was switched off and on - looking for it again"));
    // Stopped again: the switch-off seen before does not count, the camera has to be switched off and on again.
    TEST_ASSERT_TRUE(fake::loopUntil(linkStopped, 120000));
    fake::loop(60000);
    TEST_ASSERT_TRUE(linkStopped());
    fake::camera.disconnectAt = {}; // paired again meanwhile, say
    fake::advertise(lumix::STATE_STANDBY);
    fake::loop(20000);
    fake::advertise(lumix::STATE_ON);
    TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, 60000));
}

// A camera that takes the time and ends each connection at the second time write (the zone's, docs/PROTOCOL.md):
// those ends say nothing about the card, the link keeps trying.
void test_link_does_not_stop_for_closes_after_the_camera_took_the_time()
{
    startLink();
    for (int ended = 1; ended <= 3; ended++) {
        fake::camera.disconnectAt = {fake::Request::Write, fake::TIME, 1}; // in the next connection
        for (int step = 0; step < 1000 && fake::loggedCount("link: looking again in") < ended; step++)
            fake::loop(100);
        TEST_ASSERT_TRUE(fake::lineWith("link: looking again in").find("(time again: the camera disconnected (HCI "
                                                                       "0x13))") != std::string::npos);
    }
    TEST_ASSERT_FALSE(linkStopped());
    TEST_ASSERT_TRUE(fake::logged("link: looking again in 60 s"));
}

// A scan that does not start (the SoftDevice refuses it) is tried again every 10 s, while searching and while
// watching after a refusal: not at every loop step.
void test_link_tries_a_scan_that_did_not_start_every_10_s()
{
    fake::scanStartFails = true;
    startLink();
    fake::loop(1000);
    fake::scanStarts = 0;
    fake::loop(30000);
    TEST_ASSERT_EQUAL(3, fake::scanStarts);
    fake::scanStartFails = false;
    TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, 15000));
    fake::reset();
    fake::camera.refuse = {fake::Request::Write, fake::TIME};
    startLink();
    TEST_ASSERT_TRUE(fake::loopUntil(linkStopped, 5000));
    fake::scanStartFails = true;
    fake::loop(1000);
    fake::scanStarts = 0;
    fake::loop(30000);
    TEST_ASSERT_EQUAL(3, fake::scanStarts);
}

// A lost link (HCI 0x08, at the edge of the range) is not the camera's own close: never a sign that it forgot the
// card, with the clock on or off.
void test_link_does_not_take_lost_links_for_a_camera_that_forgot_the_card()
{
    for (const bool clockOn : {true, false}) {
        fake::reset();
        fake::clockOn = clockOn;
        fake::camera.disconnectAt = {fake::Request::Write, clockOn ? fake::TIME : fake::GPS_MODE};
        fake::camera.disconnectReason = BLE_HCI_CONNECTION_TIMEOUT;
        startLink();
        fake::loop(180000);
        TEST_ASSERT_FALSE(linkStopped());
        TEST_ASSERT_TRUE(fake::askedCount("connect") > 3);
    }
}

// Two closes at the time, then a connection in which the camera takes the time, then two more: the count starts
// again from the connection that took the card.
void test_link_counts_closes_at_the_time_from_the_last_connection_that_took_the_card()
{
    fake::camera.disconnectAt = {fake::Request::Write, fake::TIME};
    startLink();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::askedCount("connect") == 2 && linkPausing(); }, 60000));
    fake::camera.disconnectAt = {};
    TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, 70000));
    fake::camera.disconnectAt = {fake::Request::Write, fake::TIME};
    fake::endConnection(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::askedCount("connect") == 5; }, 200000));
    fake::loop(1000);
    TEST_ASSERT_FALSE(linkStopped());
}

void test_link_counts_early_ends_only_before_a_location_and_with_the_clock_off()
{
    fake::clockOn = false;
    fake::camera.disconnectAt = {fake::Request::Write, fake::LOCATION};
    startLink();
    TEST_ASSERT_TRUE(fake::loopUntil(linkStopped, 120000));
    TEST_ASSERT_EQUAL(3, fake::askedCount("connect"));
    fake::reset();
    fake::clockOn = false;
    connectLink();
    for (int i = 0; i < 4; i++) {
        fake::loop(1000); // each connection takes a location
        endAndReconnect(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    }
    TEST_ASSERT_TRUE(linkConnected());
}

// The handles kept from the last connection are not trusted after an error that may mean a wrong one.
// The first connection finds no writable GPS mode (say its characteristic search ended early): the next one
// looks the characteristics up again instead of using what the first kept.
void test_link_looks_the_handles_up_again_after_a_connection_without_a_writable_gps_mode()
{
    fake::camera.gpsMode = camera_link::PROPERTY_READ;
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    fake::gpsFix = true;
    fake::advertise(lumix::STATE_ON);
    link_control::start();
    TEST_ASSERT_TRUE(fake::loopUntil(linkPausing, 10000));
    fake::camera.gpsMode = camera_link::PROPERTY_WRITE;
    TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, 30000));
    TEST_ASSERT_EQUAL(2, fake::askedCount("service"));
}

void test_link_looks_the_handles_up_again_after_an_error()
{
    connectLink();
    endAndReconnect(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    TEST_ASSERT_EQUAL(1, fake::askedCount("service")); // kept
    for (const fake::Trigger &trouble : {fake::Trigger{fake::Request::Write, fake::LOCATION},
                                         fake::Trigger{fake::Request::Write, fake::GPS_MODE}}) {
        fake::reset();
        connectLink();
        fake::camera.refuse = trouble;
        endAndReconnect(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
        fake::loop(1000);
        fake::camera.refuse = {};
        endAndReconnect(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
        TEST_ASSERT_EQUAL(2, fake::askedCount("service"));
    }
    for (const bool refused : {true, false}) { // in the introduction
        fake::reset();
        connectLink();
        (refused ? fake::camera.refuse : fake::camera.disconnectAt) = {fake::Request::Read, fake::KEY};
        fake::endConnection(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
        fake::loop(7000);
        fake::camera.refuse = fake::camera.disconnectAt = {};
        TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, 70000));
        TEST_ASSERT_EQUAL(2, fake::askedCount("service"));
    }
    fake::reset(); // but not when no connection was made
    connectLink();
    fake::camera.answer = fake::Answer::NotEstablished;
    fake::endConnection(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    fake::loop(7000);
    fake::camera.answer = fake::Answer::Connects;
    TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, 70000));
    TEST_ASSERT_EQUAL(1, fake::askedCount("service"));
    fake::reset();
    fake::camera.descriptors = fake::Descriptors::Cccd;
    fake::camera.refuse = {fake::Request::Write, 0x001F}; // notifications refused
    connectLink();
    fake::camera.refuse = {};
    endAndReconnect(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    TEST_ASSERT_EQUAL(2, fake::askedCount("service"));
    fake::reset(); // kept also with the clock off, and good for the notifications
    fake::clockOn = false;
    fake::camera.descriptors = fake::Descriptors::Cccd;
    connectLink();
    endAndReconnect(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    TEST_ASSERT_EQUAL(1, fake::askedCount("service"));
    TEST_ASSERT_EQUAL(2, fake::askedCount("write 001f"));
    fake::reset();
    connectLink();
    fake::camera.disconnectAt = {fake::Request::Write, fake::GPS_MODE}; // in the setup
    fake::endConnection(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    fake::loop(7000);
    fake::camera.disconnectAt = {};
    TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, 70000));
    TEST_ASSERT_EQUAL(2, fake::askedCount("service"));
    fake::reset();
    connectLink();
    fake::gattTimeout();
    TEST_ASSERT_TRUE(fake::loopUntil(linkPausing, 1000));
    TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, 10000));
    TEST_ASSERT_EQUAL(2, fake::askedCount("service"));
}

void test_link_gives_every_connection_its_quick_retry()
{
    for (const uint8_t dialect : {pairing_record::DIALECT_NEWER, pairing_record::DIALECT_OLDER}) {
        fake::reset();
        if (dialect == pairing_record::DIALECT_OLDER)
            fake::camera.dialect = fake::Dialect::Older;
        fake::camera.answer = fake::Answer::NotEstablished;
        startLink(dialect);
        TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::loggedCount("trying again in 1 s") == 1; }, 5000));
        fake::camera.answer = fake::Answer::Connects;
        TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, 10000));
        fake::camera.answer = fake::Answer::NotEstablished;
        fake::endConnection(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
        TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::loggedCount("trying again in 1 s") == 2; }, 10000));
    }
}

// 'link off' in the middle of an introduction, then 'link on': nothing of the first is left.
void test_link_starts_afresh_after_link_off()
{
    for (const uint8_t dialect : {pairing_record::DIALECT_NEWER, pairing_record::DIALECT_OLDER}) {
        fake::reset();
        if (dialect == pairing_record::DIALECT_OLDER)
            fake::camera.dialect = fake::Dialect::Older;
        fake::camera.silent = {fake::Request::Read, 0};
        startLink(dialect);
        fake::loop(1000);
        link_control::stop(false);
        fake::camera.silent = {};
        fake::loop(1000); // the connection closes
        link_control::start(); // the GPS switched on again
        TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, fake::FIX_AFTER_ON_MS + 3000));
        TEST_ASSERT_FALSE(fake::logged("a session is running"));
    }
    fake::reset(); // from the rare search
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    fake::gpsFix = true;
    link_control::start();
    fake::loop(link_policy::RARE_AFTER_MS + 1000);
    link_control::stop(false);
    TEST_ASSERT_EQUAL(100, fake::scanIntervalMs);
    link_control::start();
    fake::loop(1000);
    TEST_ASSERT_TRUE(fake::gpsOn);
    TEST_ASSERT_EQUAL(100, fake::scanIntervalMs);
    TEST_ASSERT_TRUE(link_control::activity() == link_control::Activity::Normal);
}

void test_link_shows_what_it_does()
{
    TEST_ASSERT_TRUE(link_control::indication() == link_control::Indication::Off);
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    link_control::start();
    fake::loop(100);
    TEST_ASSERT_TRUE(link_control::indication() == link_control::Indication::Searching);
    link_control::stop(false);
    connectLink();
    TEST_ASSERT_TRUE(link_control::indication() == link_control::Indication::Connected);
}

// A standby counts from its own start, not from one before the camera was on in between.
void test_link_counts_each_standby_from_its_start()
{
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    fake::gpsFix = true;
    fake::advertise(lumix::STATE_STANDBY);
    link_control::start();
    fake::loop(link_policy::LONG_STANDBY_AFTER_MS - 60000);
    fake::advertise(lumix::STATE_ON, link_policy::MIN_RSSI_DBM - 1); // on, too far away to connect
    fake::loop(20000); // long enough for the scan of 100 ms every 1 s to hear it
    fake::advertise(lumix::STATE_STANDBY);
    fake::loop(120000);
    TEST_ASSERT_TRUE(link_control::activity() == link_control::Activity::Standby);
}

// The first location of a connection goes at once, whatever the last connection's was.
void test_link_sends_the_first_location_at_once_after_a_refusal_in_the_connection_before()
{
    connectLink();
    fake::loop(1000);
    fake::camera.refuse = {fake::Request::Write, fake::LOCATION};
    fake::loop(26000); // one refused
    fake::camera.refuse = {};
    endAndReconnect(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    fake::clearLog();
    fake::loop(500);
    TEST_ASSERT_TRUE(fake::logged("link: first location sent"));
}

// With the clock off an early end counts although a connection before it took locations.
void test_link_counts_early_ends_after_a_connection_with_locations()
{
    fake::clockOn = false;
    connectLink();
    fake::loop(1000);
    fake::camera.disconnectAt = {fake::Request::Write, fake::GPS_MODE};
    fake::endConnection(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    TEST_ASSERT_TRUE(fake::loopUntil(linkStopped, 120000));
    TEST_ASSERT_EQUAL(4, fake::askedCount("connect"));
}

void test_link_needs_a_gps_mode_and_location_it_can_write()
{
    for (const bool location : {false, true}) {
        fake::reset();
        (location ? fake::camera.location : fake::camera.gpsMode) = camera_link::PROPERTY_READ;
        startLink();
        TEST_ASSERT_TRUE(fake::loopUntil(linkPausing, 5000));
        TEST_ASSERT_TRUE(fake::logged("no writable GPS mode or location characteristic"));
        TEST_ASSERT_FALSE(fake::connectionWanted());
    }
}

void test_link_pauses_when_the_softdevice_does_not_connect()
{
    for (const uint8_t dialect : {pairing_record::DIALECT_NEWER, pairing_record::DIALECT_OLDER}) {
        fake::reset();
        if (dialect == pairing_record::DIALECT_OLDER)
            fake::camera.dialect = fake::Dialect::Older;
        fake::camera.answer = fake::Answer::ConnectRefused;
        startLink(dialect);
        fake::loop(1000);
        TEST_ASSERT_TRUE(linkPausing());
        TEST_ASSERT_EQUAL(1, fake::askedCount("connect"));
        fake::camera.answer = fake::Answer::Connects;
        TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, 10000));
    }
}

void test_link_starts_only_with_bluetooth_and_the_pairing_file()
{
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    for (bool *const part : {&fake::bluetoothReady, &fake::storeReady}) {
        *part = false;
        link_control::start();
        TEST_ASSERT_FALSE(link_control::active());
        link_control::begin();
        TEST_ASSERT_FALSE(link_control::active());
        *part = true;
    }
    link_control::stop(false); // off already: nothing to do
    TEST_ASSERT_EQUAL(0, fake::gpsOffCount);
    fake::camera.refuse = {fake::Request::Write, fake::TIME};
    startLink();
    TEST_ASSERT_TRUE(fake::loopUntil(linkStopped, 5000));
    link_control::stop(false);
    TEST_ASSERT_TRUE(link_control::state() == State::Off);
}

// Small answers: the characteristics come in several.
void test_link_finds_the_characteristics_in_several_answers()
{
    for (const fake::Dialect dialect : {fake::Dialect::Newer, fake::Dialect::Older, fake::Dialect::OlderPlain}) {
        fake::reset();
        fake::camera.dialect = dialect;
        fake::camera.characteristicsInParts = true;
        startLink(dialect == fake::Dialect::Newer ? pairing_record::DIALECT_NEWER : pairing_record::DIALECT_OLDER);
        TEST_ASSERT_TRUE(fake::loopUntil(linkConnected, 10000));
        const char *const search = dialect == fake::Dialect::Newer ? "characteristics" : "older characteristics";
        TEST_ASSERT_TRUE(fake::askedCount(search) >= 3);
    }
}

void test_link_switches_a_stopped_scan_on_again()
{
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    link_control::start();
    fake::loop(20000);
    fake::scanning = false; // a restart with new timing failed
    fake::loop(1000);
    TEST_ASSERT_TRUE(fake::scanning);
    fake::scanning = false;
    fake::loop(5000);
    TEST_ASSERT_FALSE(fake::scanning); // at most every 10 s
    fake::loop(6000);
    TEST_ASSERT_TRUE(fake::scanning);
}

// A camera that refuses locations gets the next one by the timing, not at once again and again; whatever asks for
// one sooner waits too, and one it takes starts the usual rhythm.
void checkRefusedLocations(uint8_t dialect, bool fromTheFirst, link_policy::Updates updates, int perMinute)
{
    const bool newer = dialect == pairing_record::DIALECT_NEWER;
    const char *const write = newer ? "write 0022" : "write 0050";
    const fake::Trigger refuse = {fake::Request::Write, newer ? fake::LOCATION : fake::OLDER_LOCATION};
    fake::reset();
    fake::updates = updates;
    fake::answerMs = 60; // a connection event or two
    if (fromTheFirst)
        fake::camera.refuse = refuse;
    if (newer)
        connectLink();
    else
        connectOlderLink();
    fake::loop(1000);
    fake::camera.refuse = refuse;
    const int before = fake::askedCount(write);
    fake::loop(60000);
    TEST_ASSERT_INT_WITHIN(1, perMinute, fake::askedCount(write) - before);
    if (newer) { // the camera asks: still by the timing
        const int asked = fake::askedCount(write);
        fake::notify(fake::GPS_NOTIFY, 0x01);
        fake::loop(1000);
        TEST_ASSERT_INT_WITHIN(1, asked, fake::askedCount(write));
    }
    TEST_ASSERT_TRUE(linkConnected());
    fake::camera.refuse = {};
    fake::clearLog();
    fake::loop(26000);
    TEST_ASSERT_TRUE(fake::logged(fromTheFirst ? "link: first location sent" : "link: location 2 sent (period)"));
}

void test_a_refused_location_is_tried_again_by_the_timing()
{
    for (const uint8_t dialect : {pairing_record::DIALECT_NEWER, pairing_record::DIALECT_OLDER}) {
        for (const bool fromTheFirst : {true, false}) {
            checkRefusedLocations(dialect, fromTheFirst, link_policy::Updates::Normal, 2);
            checkRefusedLocations(dialect, fromTheFirst, link_policy::Updates::Frequent, 12);
        }
    }
}

void runLinkTests()
{
    RUN_TEST(test_link_connects_and_sends_the_first_location);
    RUN_TEST(test_link_finds_a_cccd_in_a_later_answer);
    RUN_TEST(test_link_waits_for_gps_time_before_connecting);
    RUN_TEST(test_link_pauses_5_s_after_every_switch_off);
    RUN_TEST(test_link_keeps_the_scan_lines_of_its_connection_attempts_out_of_the_history);
    RUN_TEST(test_link_on_starts_the_rate_guard_afresh);
    RUN_TEST(test_link_pauses_longer_after_each_lost_connection);
    RUN_TEST(test_link_tries_a_link_not_established_again_after_1_s_once);
    RUN_TEST(test_link_stops_when_the_camera_refuses_the_time);
    RUN_TEST(test_link_scans_rarely_when_the_camera_is_away);
    RUN_TEST(test_link_stop_closes_the_connection);
    RUN_TEST(test_older_link_sends_locations_by_the_normal_timing);
    RUN_TEST(test_older_link_sends_locations_by_the_frequent_timing);
    RUN_TEST(test_older_link_slows_down_when_the_camera_answers_late);
    RUN_TEST(test_older_link_without_a_fix_says_so_once);
    RUN_TEST(test_link_sounds_each_connection_and_its_end_in_both_dialects);
    RUN_TEST(test_older_link_pauses_5_s_after_every_switch_off);
    RUN_TEST(test_older_link_pauses_longer_after_each_lost_connection);
    RUN_TEST(test_older_link_tries_a_link_not_established_again_after_1_s_once);
    RUN_TEST(test_link_ends_a_connection_whose_disconnect_was_lost);
    RUN_TEST(test_older_link_ends_a_connection_whose_disconnect_was_lost);
    RUN_TEST(test_older_link_stops_after_three_connections_without_01);
    RUN_TEST(test_older_link_counts_connections_without_01_from_the_last_one_the_camera_took_the_card_in);
    RUN_TEST(test_older_link_counts_refusals_only_in_a_row);
    RUN_TEST(test_a_refused_location_is_tried_again_by_the_timing);
    RUN_TEST(test_link_begins_by_itself_only_when_a_camera_is_paired);
    RUN_TEST(test_link_leaves_the_clock_alone_while_the_time_zone_is_lost);
    RUN_TEST(test_link_sends_the_position_and_the_time_of_this_moment);
    RUN_TEST(test_link_answers_the_camera_asking_for_a_location);
    RUN_TEST(test_link_sends_no_location_to_a_camera_switching_off);
    RUN_TEST(test_link_keeps_only_its_events_in_the_history_over_a_camera_off_and_on);
    RUN_TEST(test_link_keeps_no_line_for_a_short_fix_loss_between_locations);
    RUN_TEST(test_link_keeps_the_first_refused_location_of_a_connection);
    RUN_TEST(test_link_waits_in_standby_and_connects_when_the_camera_is_on_again);
    RUN_TEST(test_link_comes_back_from_the_rare_search);
    RUN_TEST(test_link_searches_normally_after_a_long_connection);
    RUN_TEST(test_link_leaves_other_cameras_alone);
    RUN_TEST(test_link_ends_a_connection_that_stops_answering);
    RUN_TEST(test_link_ends_a_setup_whose_disconnect_was_lost);
    RUN_TEST(test_link_enables_what_the_camera_offers);
    RUN_TEST(test_link_judges_a_refused_gps_mode_and_first_location_by_the_clock);
    RUN_TEST(test_link_only_watches_after_a_refusal_until_link_on);
    RUN_TEST(test_link_stops_after_three_closes_at_the_time_and_starts_again_after_a_switch_off_and_on);
    RUN_TEST(test_link_does_not_stop_for_closes_after_the_camera_took_the_time);
    RUN_TEST(test_link_tries_a_scan_that_did_not_start_every_10_s);
    RUN_TEST(test_link_does_not_take_lost_links_for_a_camera_that_forgot_the_card);
    RUN_TEST(test_link_counts_closes_at_the_time_from_the_last_connection_that_took_the_card);
    RUN_TEST(test_link_counts_early_ends_only_before_a_location_and_with_the_clock_off);
    RUN_TEST(test_link_looks_the_handles_up_again_after_an_error);
    RUN_TEST(test_link_looks_the_handles_up_again_after_a_connection_without_a_writable_gps_mode);
    RUN_TEST(test_link_gives_every_connection_its_quick_retry);
    RUN_TEST(test_link_starts_afresh_after_link_off);
    RUN_TEST(test_link_switches_a_stopped_scan_on_again);
    RUN_TEST(test_link_shows_what_it_does);
    RUN_TEST(test_link_counts_each_standby_from_its_start);
    RUN_TEST(test_link_sends_the_first_location_at_once_after_a_refusal_in_the_connection_before);
    RUN_TEST(test_link_counts_early_ends_after_a_connection_with_locations);
    RUN_TEST(test_link_needs_a_gps_mode_and_location_it_can_write);
    RUN_TEST(test_link_pauses_when_the_softdevice_does_not_connect);
    RUN_TEST(test_link_starts_only_with_bluetooth_and_the_pairing_file);
    RUN_TEST(test_link_finds_the_characteristics_in_several_answers);
}
