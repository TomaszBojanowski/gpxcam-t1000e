// pairing, with newer_session and older_session, against the fake camera (fake.h).
#include "log.h" // before the system headers: their LINE_MAX macro would break logger::LINE_MAX

#include <unity.h>

#include <ble_hci.h>

#include "fake.h"
#include "link_control.h"
#include "pairing.h"

using pairing::Phase;
using pairing::Result;

namespace {

bool pairingIdle()
{
    return !pairing::active();
}

bool waitingForWifi()
{
    return pairing::progress().phase == Phase::WaitingForWifi;
}

// 'pair' with a GPS fix and the test camera in pairing mode next to the card.
void startPairing()
{
    fake::gpsFix = true;
    fake::advertise(lumix::STATE_PAIRING);
    pairing::start();
    fake::waitForFix();
}

// 'pair older' so.
void startOlderPairing()
{
    fake::gpsFix = true;
    fake::advertise(lumix::STATE_PAIRING);
    pairing::startOlder();
    fake::waitForFix();
}

// Three attempts that each wait 300 s for the Wi-Fi step, with the pauses between them.
constexpr uint32_t THREE_ATTEMPTS_MS = 20 * 60000;

// A link stopped because the camera refused the card, its slow watch for a switch-off and on running.
void refuseTheLink()
{
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    fake::gpsFix = true;
    fake::camera.refuse = {fake::Request::Write, fake::TIME};
    fake::advertise(lumix::STATE_ON);
    link_control::start();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return link_control::state() == link_control::State::Stopped; }, 10000));
    fake::loop(30000);
    TEST_ASSERT_TRUE(fake::scanning);
    fake::camera.refuse = {};
}

} // namespace

void test_pairing_pairs_a_newer_camera_and_starts_the_link()
{
    startPairing();
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 30000));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Paired);
    TEST_ASSERT_TRUE(fake::record.paired);
    TEST_ASSERT_EQUAL(pairing_record::DIALECT_NEWER, fake::record.dialect);
    TEST_ASSERT_EQUAL(1, fake::pairedSounds);
    TEST_ASSERT_TRUE(fake::logged("pair: paired with camera 123456789a"));
    TEST_ASSERT_TRUE(link_control::active());
}

void test_pairing_switches_to_the_older_dialect_and_waits_for_the_wifi_step()
{
    fake::camera.dialect = fake::Dialect::Older;
    fake::camera.knowsCard = false; // until the computer's Wi-Fi step
    fake::gpsFix = true;
    fake::advertise(lumix::STATE_PAIRING, -77);
    pairing::start();
    TEST_ASSERT_EQUAL(1, fake::pairingSounds);
    TEST_ASSERT_TRUE(fake::loopUntil(waitingForWifi, 30000));
    TEST_ASSERT_EQUAL(-77, fake::connectedTo.rssi); // the camera that was found
    fake::loop(1000);
    TEST_ASSERT_TRUE(fake::logged("switching to the older dialect"));
    // The newer session ended after its connection had: the older one starts at once.
    TEST_ASSERT_FALSE(fake::logged("an earlier connection was still open"));
    TEST_ASSERT_EQUAL(2, fake::askedCount("connect"));
    TEST_ASSERT_TRUE(fake::logged("older: app register identity 4D454930-0100-1000-8001-A1B2C3D4E5F6 name T1000-E"));
    TEST_ASSERT_FALSE(fake::kept("register identity")); // sent for the app, not in 'log' and Copy log
    TEST_ASSERT_TRUE(pairing::active());
    fake::notify(fake::OLDER_LOCATION_NOTIFY, lumix::OLDER_KNOWN); // the Wi-Fi step is done
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 10000));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Paired);
    TEST_ASSERT_EQUAL(pairing_record::DIALECT_OLDER, fake::record.dialect);
}

void test_pairing_an_older_camera_takes_the_time_of_the_last_fix_when_the_gps_lost_it()
{
    fake::camera.dialect = fake::Dialect::Older;
    fake::camera.knowsCard = false;
    startPairing();
    TEST_ASSERT_TRUE(fake::loopUntil(waitingForWifi, 30000));
    fake::gpsFix = false; // the card carried indoors to the computer
    fake::loop(120000);
    fake::notify(fake::OLDER_LOCATION_NOTIFY, lumix::OLDER_KNOWN); // the Wi-Fi step is done
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 10000));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Paired);
    TEST_ASSERT_EQUAL(1, fake::loggedCount("older: no fresh GPS time - the time of the fix 120 s ago"));
}

// The camera put into pairing mode after the search started, indoors, where the GPS lost its fix meanwhile.
void test_pairing_a_newer_camera_takes_the_time_of_the_last_fix_when_the_gps_lost_it()
{
    fake::gpsFix = true;
    pairing::start();
    fake::waitForFix();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::logged("pair: GPS time ok"); }, 5000));
    fake::gpsFix = false;
    fake::loop(30000);
    fake::advertise(lumix::STATE_PAIRING);
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 30000));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Paired);
    TEST_ASSERT_EQUAL(1, fake::askedCount("write 001a"));
    TEST_ASSERT_EQUAL(1, fake::loggedCount("camera: no fresh GPS time - the time of the fix 30 s ago"));
}

void test_pairing_tries_a_link_that_never_came_up_five_times_at_once()
{
    fake::camera.answer = fake::Answer::NoAnswer;
    startPairing();
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 120000));
    TEST_ASSERT_EQUAL(5, fake::loggedCount("pair: quick retry"));
    TEST_ASSERT_EQUAL(6, fake::askedCount("connect"));
    TEST_ASSERT_TRUE(fake::logged("given up - no connection to the camera after 5 quick retries (last: no answer"));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Failed);
}

void test_pairing_pauses_between_three_attempts_then_gives_up()
{
    fake::camera.disconnectAt = {fake::Request::Mtu, 0};
    fake::camera.disconnectReason = BLE_HCI_CONNECTION_TIMEOUT;
    startPairing();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::logged("pair: next attempt in 30 s"); }, 60000));
    TEST_ASSERT_EQUAL(2, pairing::progress().attempt);
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 120000));
    TEST_ASSERT_EQUAL(0, pairing::progress().attempt); // none runs
    TEST_ASSERT_EQUAL(3, fake::askedCount("connect"));
    TEST_ASSERT_TRUE(fake::logged("pair: next attempt in 10 s"));
    TEST_ASSERT_TRUE(fake::logged("pair: next attempt in 30 s"));
    TEST_ASSERT_TRUE(fake::logged("pair: given up - all attempts failed"));
    TEST_ASSERT_EQUAL(1, fake::refuseSounds);
}

void test_pairing_without_a_camera_keeps_the_gps_for_another_try()
{
    fake::gpsFix = true;
    pairing::start();
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 130000));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::NoCamera);
    TEST_ASSERT_FALSE(fake::scanning); // as before the session
    TEST_ASSERT_TRUE(fake::gpsOn);
    TEST_ASSERT_TRUE(fake::logged("pair: GPS on for 600 s, for another try"));
    fake::loop(600000);
    TEST_ASSERT_FALSE(fake::gpsOn);
}

void test_pairing_leaves_no_scan_on_after_a_diag_scan_that_ended_meanwhile()
{
    fake::scanning = true; // a 'diag scan' run switched it on
    fake::scanForDump = true;
    fake::gpsFix = true;
    pairing::start();
    fake::loop(5000);
    fake::scanning = false; // the run ends and switches it off; the search switches it on again
    fake::scanForDump = false;
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 130000));
    TEST_ASSERT_FALSE(fake::scanning);
}

// 'link off' while pairing: the link stays off after it.
void test_pairing_keeps_the_link_off_when_asked_during_the_session()
{
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    fake::gpsFix = true;
    link_control::start();
    fake::loop(100);
    pairing::start();
    TEST_ASSERT_TRUE(pairing::keepLinkOff());
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 130000));
    TEST_ASSERT_FALSE(link_control::active());
    TEST_ASSERT_FALSE(fake::scanning);
    fake::loop(600000); // the GPS kept for another try goes off
    TEST_ASSERT_FALSE(fake::gpsOn);
}

// 'link off' during a pairing that then pairs a camera: the link stays off after it, whether it was on before or
// not (a pairing that pairs starts it otherwise), and the GPS goes off: it is not kept for another try.
void test_pairing_keeps_the_link_off_when_asked_during_a_session_that_pairs()
{
    for (const bool linkOnBefore : {true, false}) {
        fake::reset();
        fake::pairCamera(pairing_record::DIALECT_NEWER);
        fake::gpsFix = true;
        if (linkOnBefore)
            link_control::start();
        fake::loop(100);
        pairing::start();
        TEST_ASSERT_TRUE(pairing::keepLinkOff());
        fake::advertise(lumix::STATE_PAIRING);
        TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 30000));
        TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Paired);
        TEST_ASSERT_FALSE(link_control::active());
        TEST_ASSERT_EQUAL(0, pairing::gpsHoldSeconds());
        TEST_ASSERT_FALSE(fake::gpsOn);
        TEST_ASSERT_FALSE(fake::logged("for another try"));
    }
}

// 'unpair' while pairing (no camera paired any more): the link cannot start after it, and GPS and
// scanning go back as they were instead of staying on with no owner.
void test_pairing_puts_gps_and_scan_back_when_the_link_cannot_start_after_it()
{
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    fake::gpsFix = true;
    link_control::start();
    fake::loop(100);
    pairing::start();
    fake::record.paired = false;
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 130000));
    TEST_ASSERT_FALSE(link_control::active());
    TEST_ASSERT_FALSE(fake::scanning);
    fake::loop(600000);
    TEST_ASSERT_FALSE(fake::gpsOn);
}

// Pair again on a link the camera refused: the link's slow watch stops for the pairing, which looks for the camera
// at the normal timing (radio 50 ms of every 100 ms, bluetooth.cpp) and alone, no scan of the link while it connects.
void test_pairing_on_a_refused_link_scans_alone_at_the_normal_timing()
{
    refuseTheLink();
    pairing::start(); // the camera is on, not in pairing mode yet
    fake::loop(5000);
    TEST_ASSERT_EQUAL(100, fake::scanIntervalMs);
    fake::advertise(lumix::STATE_PAIRING);
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 30000));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Paired);
    TEST_ASSERT_FALSE(fake::logged("scan: could not start"));
    TEST_ASSERT_TRUE(link_control::active());
}

// A pairing on a refused link that does not pair: the link starts again, as after a pairing on a running one; a
// camera that still does not know the card stops it again.
void test_a_pairing_on_a_refused_link_that_does_not_pair_starts_the_link_again()
{
    refuseTheLink();
    pairing::start(); // the camera stays on, never in pairing mode
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 300000));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::NotInPairingMode);
    TEST_ASSERT_TRUE(link_control::active());
}

// Pairing always writes the time, so with the time zone lost it would set the camera's clock: not possible until a
// zone is chosen, and nothing switched on for it.
void test_pairing_is_not_possible_while_the_time_zone_is_lost()
{
    fake::zoneLost = true;
    fake::gpsFix = true;
    fake::advertise(lumix::STATE_PAIRING);
    pairing::start();
    TEST_ASSERT_FALSE(pairing::active());
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::NotPossible);
    TEST_ASSERT_TRUE(fake::kept("pair: not possible - the time zone was lost; choose it first ('tz <zone>' or the card "
                                "page)"));
    TEST_ASSERT_EQUAL(1, fake::refuseSounds);
    pairing::prepare();
    TEST_ASSERT_FALSE(fake::gpsOn);
}

void test_pairing_starts_the_link_again_when_it_ends()
{
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    fake::gpsFix = true;
    link_control::start();
    fake::loop(100);
    pairing::start();
    TEST_ASSERT_FALSE(link_control::active());
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 130000));
    TEST_ASSERT_TRUE(link_control::active());
}

// The camera's services and characteristics in 'log' and Copy log, for the next test build: every UUID in full
// (Copy log leaves 32 hex digits as they are, docs/page.js), its properties (r, w, c: without response, n, i)
// and its CCCD, no values. Once per pairing, after the introduction, while the camera waits for the Wi-Fi step.
void test_an_older_pairing_lists_the_cameras_gatt_once()
{
    fake::camera.dialect = fake::Dialect::OlderPlain;
    fake::camera.knowsCard = false; // three attempts
    startOlderPairing();
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, THREE_ATTEMPTS_MS));
    TEST_ASSERT_EQUAL(3, fake::loggedCount("older: introduced"));
    TEST_ASSERT_EQUAL(1, fake::loggedCount("gatt: service 0040 054ac620321411e6ac0d0002a5d5c51b"));
    TEST_ASSERT_TRUE(fake::kept("gatt: 0042 r---- 03e23a31a54c40faa668de9acdc910bb"));
    TEST_ASSERT_TRUE(fake::kept("gatt: 0052 ---n- 37701b8032a711e6bb830002a5d5c51b cccd"));
    TEST_ASSERT_EQUAL(1, fake::loggedCount(" cccd")); // no other characteristic has one
    TEST_ASSERT_TRUE(fake::kept("gatt: 0056 -w--- 8d08a420321311e68aca0002a5d5c51b"));
    TEST_ASSERT_TRUE(fake::kept("gatt: 1 service, 9 characteristics"));
    TEST_ASSERT_EQUAL(0, fake::longLines());
}

// A camera with neither identifier: the list says what it has before the attempt fails.
void test_an_older_pairing_lists_the_gatt_of_a_camera_without_either_identifier_then_fails()
{
    fake::camera.dialect = fake::Dialect::OlderPlain;
    fake::camera.plainIdentifier = false;
    startOlderPairing();
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, THREE_ATTEMPTS_MS));
    TEST_ASSERT_TRUE(fake::kept("gatt: 0058 -w--- cd7a71a0321311e68f560002a5d5c51b"));
    TEST_ASSERT_EQUAL(1, fake::loggedCount("gatt: service 0040"));
    TEST_ASSERT_TRUE(fake::logged("pair: attempt 1/3 failed - identifier: not on this camera"));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Failed);
}

void test_a_disconnect_during_the_gatt_list_keeps_why_the_attempt_failed()
{
    fake::camera.dialect = fake::Dialect::OlderPlain;
    fake::camera.plainIdentifier = false;
    fake::camera.disconnectAt = {fake::Request::Read, fake::OLDER_SERVICE};
    startOlderPairing();
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, THREE_ATTEMPTS_MS));
    TEST_ASSERT_TRUE(fake::kept("gatt: list cut short - the camera disconnected (HCI 0x13)"));
    TEST_ASSERT_TRUE(fake::logged("pair: attempt 1/3 failed - identifier: not on this camera"));
}

// 'log' keeps the last logger::HISTORY_LINES lines: a whole older pairing of three attempts, from its start to its
// end, with the GATT list of a camera as large as the S5II (about 110 lines alone), and a quarter of the history
// to spare, so that Copy log has all of it also after a few lines of the link.
void test_three_older_attempts_with_the_gatt_list_of_a_camera_as_large_as_the_s5ii_stay_in_log()
{
    fake::camera.dialect = fake::Dialect::Older;
    fake::camera.largeGatt = true;
    fake::camera.knowsCard = false; // no Wi-Fi step done: three attempts
    fake::clearLog();
    startOlderPairing();
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, THREE_ATTEMPTS_MS));
    TEST_ASSERT_TRUE(fake::logged("pair: attempt 3/3 failed"));
    TEST_ASSERT_TRUE(fake::kept("gatt: 11 services, 99 characteristics"));
    TEST_ASSERT_LESS_OR_EQUAL(logger::HISTORY_LINES * 3 / 4, fake::keptLines());
}

// Where in fake::requests the first request is that starts with `prefix`; requests.size() if none.
size_t firstRequest(const char *prefix)
{
    for (size_t i = 0; i < fake::requests.size(); i++)
        if (fake::requests[i].rfind(prefix, 0) == 0)
            return i;
    return fake::requests.size();
}

// The GATT list waits for nothing the camera needs. A tester's S5 answered the attribute search one attribute at a
// time (18 s) and sent 01 while it ran: the time comes at once, the rest of the list after it, before the end.
void test_01_during_the_gatt_list_gets_the_time_at_once_and_the_list_still_ends()
{
    fake::camera.dialect = fake::Dialect::OlderPlain;
    fake::camera.attributeAnswerMs = 1500;
    fake::camera.knowsCard = false; // until the Wi-Fi step
    startOlderPairing();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::askedCount("attributes 0001") == 1; }, 60000));
    fake::loop(3000);
    fake::notify(fake::OLDER_LOCATION_NOTIFY, lumix::OLDER_KNOWN); // the Wi-Fi step is done
    fake::loop(2 * 1500);
    TEST_ASSERT_EQUAL(1, fake::askedCount("write 004c"));
    TEST_ASSERT_FALSE(fake::logged("gatt: 1 service"));
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 60000));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Paired);
    TEST_ASSERT_TRUE(fake::kept("gatt: 1 service, 9 characteristics"));
    TEST_ASSERT_EQUAL(1, fake::askedCount("write 004c")); // the list went on without another time
}

// So also between the declarations, the second half of the list.
void test_01_between_the_declarations_gets_the_time_at_once()
{
    fake::camera.dialect = fake::Dialect::OlderPlain;
    fake::camera.knowsCard = false;
    fake::answerMs = 200;
    startOlderPairing();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::logged("gatt: 0042"); }, 60000));
    fake::notify(fake::OLDER_LOCATION_NOTIFY, lumix::OLDER_KNOWN);
    fake::loop(1000);
    TEST_ASSERT_EQUAL(1, fake::askedCount("write 004c"));
    TEST_ASSERT_FALSE(fake::logged("gatt: 1 service"));
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 60000));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Paired);
    TEST_ASSERT_TRUE(fake::kept("gatt: 1 service, 9 characteristics"));
    TEST_ASSERT_EQUAL(1, fake::askedCount("write 004c"));
}

// The camera took the time: the card is paired, whatever becomes of the rest of the list.
void startedListAfterTheTime()
{
    fake::camera.dialect = fake::Dialect::OlderPlain;
    fake::camera.attributeAnswerMs = 1500;
    startOlderPairing();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::logged("older: time written"); }, 60000));
    fake::loop(2000);
    TEST_ASSERT_TRUE(pairing::active());
}

void test_a_disconnect_in_the_list_after_the_time_takes_the_card()
{
    startedListAfterTheTime();
    fake::endConnection(BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 1000));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Paired);
    TEST_ASSERT_TRUE(fake::kept("gatt: list cut short - the camera disconnected (HCI 0x13)"));
}

void test_a_list_without_an_answer_after_the_time_takes_the_card()
{
    startedListAfterTheTime();
    fake::camera.silent = {fake::Request::Attributes, 0};
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 10000));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Paired);
    TEST_ASSERT_TRUE(fake::kept("gatt: list cut short - no answer in 5 s"));
}

void test_an_att_timeout_in_the_list_after_the_time_takes_the_card()
{
    startedListAfterTheTime();
    fake::gattTimeout();
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 1000));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Paired);
    TEST_ASSERT_TRUE(fake::kept("gatt: list cut short - no ATT answer for 30 s"));
}

// Without an answer to one request of the list the connection is of no more use (ATT: one request at a time). Only
// its attempt ends; the next one has no list, and the Wi-Fi step done meanwhile counts.
void test_a_list_without_an_answer_ends_only_its_attempt()
{
    for (const fake::Request silent : {fake::Request::Attributes, fake::Request::Read}) {
        fake::reset();
        fake::camera.dialect = fake::Dialect::OlderPlain;
        fake::camera.knowsCard = false;
        fake::camera.silent = {silent, silent == fake::Request::Read ? fake::OLDER_SERVICE : (uint16_t)0};
        startOlderPairing();
        TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::logged("gatt: list cut short"); }, 60000));
        fake::camera.silent = {};
        fake::camera.knowsCard = true; // the Wi-Fi step is done: the camera knows the card from now on
        TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, THREE_ATTEMPTS_MS));
        TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Paired);
        TEST_ASSERT_TRUE(fake::logged("pair: attempt 1/3 failed - GATT list: no answer in 5 s"));
        TEST_ASSERT_FALSE(fake::logged("a session is running"));
        TEST_ASSERT_EQUAL(1, fake::loggedCount("gatt: list cut short"));
    }
}

void test_an_att_timeout_in_the_list_ends_only_its_attempt()
{
    fake::camera.dialect = fake::Dialect::OlderPlain;
    fake::camera.knowsCard = false;
    fake::camera.attributeAnswerMs = 1500;
    startOlderPairing();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::askedCount("attributes 0001") == 1; }, 60000));
    fake::gattTimeout();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::logged("pair: attempt 1/3 failed"); }, 1000));
    TEST_ASSERT_TRUE(fake::logged("pair: attempt 1/3 failed - no ATT answer for 30 s"));
    TEST_ASSERT_TRUE(fake::kept("gatt: list cut short - no ATT answer for 30 s"));
    fake::camera.knowsCard = true;
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, THREE_ATTEMPTS_MS));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Paired);
}

// What ends the list of a failed introduction does not become why the attempt failed.
void test_a_list_that_ends_early_keeps_why_the_attempt_failed()
{
    for (const bool attTimeout : {false, true}) {
        fake::reset();
        fake::camera.dialect = fake::Dialect::OlderPlain;
        fake::camera.plainIdentifier = false;
        fake::camera.silent = {fake::Request::Attributes, 0};
        startOlderPairing();
        TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::askedCount("attributes 0001") == 1; }, 60000));
        if (attTimeout)
            fake::gattTimeout();
        TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::logged("pair: attempt 1/3 failed"); }, 10000));
        TEST_ASSERT_TRUE(fake::logged("pair: attempt 1/3 failed - identifier: not on this camera"));
        TEST_ASSERT_TRUE(fake::kept(attTimeout ? "gatt: list cut short - no ATT answer for 30 s"
                                               : "gatt: list cut short - no answer in 5 s"));
    }
}

// The camera sent 01 and then refused the time: the rest of the list still comes, the time is not tried again at
// every answer, and the refusal is why the attempt failed.
void test_a_refused_time_goes_on_with_the_paused_list()
{
    fake::camera.dialect = fake::Dialect::OlderPlain;
    fake::camera.attributeAnswerMs = 1500;
    fake::camera.knowsCard = false;
    fake::camera.refuse = {fake::Request::Write, fake::OLDER_TIME};
    startOlderPairing();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::askedCount("attributes 0001") == 1; }, 60000));
    fake::notify(fake::OLDER_LOCATION_NOTIFY, lumix::OLDER_KNOWN);
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::logged("pair: attempt 1/3 failed"); }, 60000));
    TEST_ASSERT_TRUE(fake::logged("pair: attempt 1/3 failed - time: refused (GATT"));
    TEST_ASSERT_TRUE(fake::kept("gatt: 1 service, 9 characteristics"));
    TEST_ASSERT_EQUAL(1, fake::askedCount("write 004c"));
}

// Copy log hides no bytes of a notification, so only its first 8 are logged.
void test_only_the_first_8_bytes_of_a_notification_are_logged()
{
    fake::camera.dialect = fake::Dialect::OlderPlain;
    fake::camera.knowsCard = false;
    startOlderPairing();
    TEST_ASSERT_TRUE(fake::loopUntil(waitingForWifi, 30000));
    fake::loop(1000);
    fake::notify(fake::OLDER_LOCATION_NOTIFY, {0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a});
    fake::loop(100);
    TEST_ASSERT_TRUE(fake::logged("(location notify), 10 bytes: 11 12 13 14 15 16 17 18"));
    TEST_ASSERT_FALSE(fake::logged("17 18 19"));
}

// A camera that knows the card sends 01 right after the device name: the time first, the list after it.
void test_a_camera_that_knows_the_card_gets_the_time_before_the_gatt_list()
{
    fake::camera.dialect = fake::Dialect::OlderPlain;
    fake::camera.attributeAnswerMs = 1500;
    startOlderPairing();
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 60000));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Paired);
    TEST_ASSERT_LESS_THAN(firstRequest("attributes"), firstRequest("write 004c"));
    TEST_ASSERT_TRUE(fake::kept("gatt: 1 service, 9 characteristics"));
}

// A refused introduction still leaves the list in the log, before the attempt ends.
void test_a_refused_introduction_lists_the_gatt_before_the_attempt_ends()
{
    fake::camera.dialect = fake::Dialect::OlderPlain;
    fake::camera.attributeAnswerMs = 1500;
    fake::camera.refuse = {fake::Request::Write, fake::OLDER_PLAIN_DEVICE_ID};
    startOlderPairing();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::logged("pair: attempt 1/3 failed"); }, 60000));
    TEST_ASSERT_TRUE(fake::kept("gatt: 1 service, 9 characteristics"));
    TEST_ASSERT_TRUE(fake::logged("pair: attempt 1/3 failed - identifier: refused (GATT"));
}

// The pairing closes its connection as it ends, and a camera may take seconds to let it go (a tester's S5: over
// 2 s). The link waits for that end instead of finding the connection open and pausing 5 s.
void test_the_link_after_a_pairing_waits_for_the_pairings_connection_to_close()
{
    for (const fake::Dialect dialect : {fake::Dialect::Newer, fake::Dialect::OlderPlain}) {
        fake::reset();
        fake::camera.dialect = dialect;
        fake::camera.closeMs = 3000;
        startPairing();
        TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 60000));
        TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Paired);
        fake::advertise(lumix::STATE_ON); // the camera leaves pairing mode at once
        fake::loop(5000);
        TEST_ASSERT_FALSE(fake::logged("an earlier connection was still open"));
        TEST_ASSERT_TRUE(fake::logged("link: connected to camera"));
    }
}

void test_pairing_without_gps_time_gives_up_after_two_minutes()
{
    fake::advertise(lumix::STATE_PAIRING);
    pairing::start();
    fake::loop(119000);
    TEST_ASSERT_TRUE(pairing::active());
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 2000));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::NoGpsFix);
    TEST_ASSERT_EQUAL(1, fake::refuseSounds);
    TEST_ASSERT_EQUAL(0, fake::askedCount("connect"));
}

void test_pairing_looks_two_minutes_and_says_when_the_camera_was_not_in_pairing_mode()
{
    for (const bool there : {false, true}) {
        fake::reset();
        fake::gpsFix = true;
        if (there)
            fake::advertise(lumix::STATE_ON);
        pairing::start();
        fake::waitForFix();
        fake::loop(119000);
        TEST_ASSERT_TRUE(pairing::active());
        TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 2000));
        TEST_ASSERT_TRUE(pairing::progress().lastResult == (there ? Result::NotInPairingMode : Result::NoCamera));
        TEST_ASSERT_EQUAL(0, fake::askedCount("connect"));
    }
    pairing::start(); // the next session starts without that
    fake::stopAdvertising();
    fake::loop(40000);
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 130000));
}

// A report older than REPORT_FRESH_MS says nothing about the camera now: it has left pairing mode.
void test_pairing_connects_only_on_a_fresh_report()
{
    fake::advertise(lumix::STATE_PAIRING);
    pairing::start();
    fake::loop(100); // no GPS time yet
    fake::scanning = true; // as a scan that was on before
    fake::loop(100);
    fake::stopAdvertising();
    fake::loop(link_policy::REPORT_FRESH_MS + 500);
    fake::gpsFix = true;
    fake::loop(10000);
    TEST_ASSERT_EQUAL(0, fake::askedCount("connect"));
    fake::advertise(lumix::STATE_PAIRING);
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 10000));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Paired);
}

// Radio: off for the connection; a scan that stops under the search is switched on again, at most every second.
void test_pairing_keeps_the_scan_for_its_search_only()
{
    fake::gpsFix = true;
    pairing::start();
    fake::waitForFix();
    fake::loop(3000);
    TEST_ASSERT_TRUE(fake::scanning);
    fake::scanning = false;
    fake::loop(50);
    TEST_ASSERT_TRUE(fake::scanning);
    fake::scanning = false;
    fake::loop(500);
    TEST_ASSERT_FALSE(fake::scanning);
    fake::loop(600);
    TEST_ASSERT_TRUE(fake::scanning);
    fake::camera.silent = {fake::Request::Read, 0};
    fake::advertise(lumix::STATE_PAIRING);
    fake::loop(500);
    TEST_ASSERT_TRUE(fake::linkUp());
    TEST_ASSERT_FALSE(fake::scanning);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(fake::SERIAL, fake::connectedTo.camera.serial, lumix::SERIAL_LENGTH);
}

void test_pairing_that_cannot_be_saved_or_started_says_so()
{
    fake::saveOk = false;
    startPairing();
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 30000));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::NotSaved);
    TEST_ASSERT_EQUAL(1, fake::refuseSounds);
    TEST_ASSERT_EQUAL(0, fake::pairedSounds);
    TEST_ASSERT_FALSE(fake::record.paired);
    for (bool *const part : {&fake::storeWritable, &fake::storeReady, &fake::bluetoothReady}) {
        fake::reset();
        *part = false;
        startPairing();
        TEST_ASSERT_FALSE(pairing::active());
        TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::NotPossible);
        TEST_ASSERT_EQUAL(1, fake::refuseSounds);
        TEST_ASSERT_FALSE(fake::gpsOn);
        *part = true;
        startPairing(); // clears the result
        pairing::stop();
    }
}

// A cancelled session: the GPS stays for another try, or not before System OFF; the next session starts afresh.
void test_pairing_cancelled_keeps_the_gps_only_for_another_try()
{
    startPairing();
    pairing::stop();
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Cancelled);
    TEST_ASSERT_TRUE(fake::gpsOn);
    TEST_ASSERT_EQUAL(600, pairing::gpsHoldSeconds());
    fake::loop(599000);
    TEST_ASSERT_EQUAL(1, pairing::gpsHoldSeconds());
    TEST_ASSERT_TRUE(fake::gpsOn);
    fake::loop(2000);
    TEST_ASSERT_EQUAL(0, pairing::gpsHoldSeconds());
    TEST_ASSERT_FALSE(fake::gpsOn);
    fake::stopAdvertising();
    pairing::start();
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::None);
    pairing::stop(false);
    TEST_ASSERT_FALSE(fake::gpsOn);
    TEST_ASSERT_EQUAL(0, pairing::gpsHoldSeconds());
}

// 'pair prepare' switches the GPS on for ten minutes; a session takes the hold over, and a GPS that was on for
// something else stays on after it.
// 'pair prepare' (the card page sends it on connecting to an unpaired card) when 'pair' would be refused: no GPS
// kept on for it.
void test_pairing_is_not_prepared_when_it_is_not_possible()
{
    for (int cause = 0; cause < 3; cause++) {
        fake::reset();
        fake::bluetoothReady = cause != 0;
        fake::storeReady = cause != 1;
        fake::storeWritable = cause != 2;
        pairing::prepare();
        TEST_ASSERT_EQUAL(0, pairing::gpsHoldSeconds());
        TEST_ASSERT_FALSE(fake::gpsOn);
    }
}

void test_pairing_prepared_takes_over_the_gps()
{
    pairing::prepare();
    TEST_ASSERT_TRUE(fake::gpsOn);
    TEST_ASSERT_EQUAL(600, pairing::gpsHoldSeconds());
    fake::loop(300000);
    TEST_ASSERT_EQUAL(300, pairing::gpsHoldSeconds());
    pairing::start();
    TEST_ASSERT_EQUAL(0, pairing::gpsHoldSeconds());
    pairing::prepare(); // not during a session
    TEST_ASSERT_EQUAL(0, pairing::gpsHoldSeconds());
    pairing::stop(false);
    TEST_ASSERT_FALSE(fake::gpsOn); // it was on for the pairing only
    fake::reset();
    fake::gpsOn = true;
    startPairing();
    pairing::stop(false);
    TEST_ASSERT_TRUE(fake::gpsOn);
    fake::reset();
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    link_control::start();
    pairing::prepare(); // the link runs the GPS
    TEST_ASSERT_EQUAL(0, pairing::gpsHoldSeconds());
    fake::reset();
    pairing::prepare(); // then 'link on': the hold runs out without switching the link's GPS off
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    fake::gpsFix = true;
    fake::advertise(lumix::STATE_ON);
    link_control::start();
    fake::loop(650000);
    TEST_ASSERT_EQUAL(0, pairing::gpsHoldSeconds());
    TEST_ASSERT_TRUE(fake::gpsOn);
}

// The link's GPS stays on for the pairing, and the link comes back only if it was on.
void test_pairing_takes_the_links_gps_over()
{
    TEST_ASSERT_FALSE(pairing::keepLinkOff()); // no session
    fake::gpsFix = true;
    pairing::start();
    TEST_ASSERT_TRUE(pairing::keepLinkOff()); // a session that pairs would start the link
    TEST_ASSERT_FALSE(pairing::keepLinkOff()); // already kept off
    pairing::stop();
    fake::reset();
    fake::pairCamera(pairing_record::DIALECT_NEWER);
    link_control::start();
    pairing::start();
    TEST_ASSERT_EQUAL(0, fake::gpsOffCount);
    TEST_ASSERT_TRUE(fake::gpsOn);
    pairing::stop();
    TEST_ASSERT_TRUE(link_control::active());
    TEST_ASSERT_EQUAL(0, pairing::progress().attempt); // idle
}

// A camera whose newer-dialect connection does not close in time: an attempt of its own, not the end of the pairing.
void test_pairing_goes_on_when_the_switch_of_dialect_finds_the_connection_open()
{
    fake::camera.dialect = fake::Dialect::Older;
    fake::camera.closeMs = 8000;
    startPairing();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::logged("pair: attempt 1/3 failed"); }, 10000));
    TEST_ASSERT_TRUE(fake::logged("pair: attempt 1/3 failed - an earlier connection was still open - closed now"));
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 60000));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Paired);
    TEST_ASSERT_EQUAL(pairing_record::DIALECT_OLDER, fake::record.dialect);
}

// A list request the SoftDevice does not make ends the list, not the pairing.
void test_a_list_the_softdevice_refuses_does_not_stop_the_pairing()
{
    for (const fake::Trigger &trigger : {fake::Trigger{fake::Request::Attributes, 0},
                                         fake::Trigger{fake::Request::Read, fake::OLDER_SERVICE}}) {
        fake::reset();
        fake::camera.dialect = fake::Dialect::OlderPlain;
        fake::camera.knowsCard = false;
        fake::camera.deny = trigger;
        startOlderPairing();
        TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::logged("refused by the SoftDevice"); }, 30000));
        TEST_ASSERT_TRUE(pairing::active());
        fake::notify(fake::OLDER_LOCATION_NOTIFY, lumix::OLDER_KNOWN);
        TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 5000));
        TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Paired);
    }
}

// A list paused in an attempt that then ended is not gone on with in the next one.
void test_a_paused_list_ends_with_its_attempt()
{
    fake::camera.dialect = fake::Dialect::OlderPlain;
    fake::camera.attributeAnswerMs = 1500;
    fake::camera.knowsCard = false;
    fake::camera.disconnectAt = {fake::Request::Write, fake::OLDER_TIME};
    startOlderPairing();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::askedCount("attributes 0001") == 1; }, 60000));
    fake::notify(fake::OLDER_LOCATION_NOTIFY, lumix::OLDER_KNOWN);
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::logged("pair: attempt 1/3 failed"); }, 10000));
    fake::camera.disconnectAt = {};
    fake::camera.knowsCard = true;
    const int before = fake::loggedCount("gatt:");
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 30000));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Paired);
    TEST_ASSERT_EQUAL(before, fake::loggedCount("gatt:"));
}

// A camera without the characteristics of its name and text (in the clear: and the key) pairs all the same.
void test_pairing_an_older_camera_without_its_name_and_text()
{
    for (const fake::Dialect dialect : {fake::Dialect::Older, fake::Dialect::OlderPlain}) {
        fake::reset();
        fake::camera.dialect = dialect;
        fake::camera.cameraReads = false;
        startOlderPairing();
        TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 60000));
        TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Paired);
    }
}

// The scan goes back to how it was before the session.
void test_pairing_puts_the_scan_back()
{
    for (const bool wasOn : {false, true}) {
        fake::reset();
        fake::gpsFix = true;
        fake::scanning = wasOn;
        pairing::start(); // no camera: cancelled while it searches
        fake::waitForFix();
        fake::loop(500);
        TEST_ASSERT_TRUE(fake::scanning);
        pairing::stop();
        TEST_ASSERT_EQUAL(wasOn, fake::scanning);
        fake::camera.silent = {fake::Request::Read, 0};
        startPairing(); // cancelled in the connection, the scan off for it
        fake::loop(500);
        TEST_ASSERT_FALSE(fake::scanning);
        pairing::stop();
        TEST_ASSERT_EQUAL(wasOn, fake::scanning);
    }
}

// A quick retry is no attempt, and an attempt that cannot start is one.
void test_pairing_counts_only_attempts_that_reached_the_camera()
{
    fake::camera.answer = fake::Answer::NotEstablished;
    startPairing();
    TEST_ASSERT_TRUE(fake::loopUntil([] { return fake::loggedCount("pair: quick retry") == 2; }, 10000));
    fake::camera.answer = fake::Answer::Connects;
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 10000));
    TEST_ASSERT_EQUAL(0, fake::loggedCount("pair: attempt 2/3"));
    TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Paired);
    for (const bool older : {false, true}) {
        fake::reset();
        fake::camera.answer = fake::Answer::ConnectRefused;
        if (older)
            startOlderPairing();
        else
            startPairing();
        TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 60000));
        TEST_ASSERT_TRUE(fake::logged("pair: attempt 3/3 failed - connect: refused by the SoftDevice"));
        TEST_ASSERT_TRUE(pairing::progress().lastResult == Result::Failed);
    }
}

// A connection that does not close holds the link up for a limited time only, and the log says why it waits.
void test_the_link_after_a_pairing_does_not_wait_forever_for_the_close()
{
    fake::camera.dialect = fake::Dialect::OlderPlain;
    fake::camera.closeMs = 30000;
    startOlderPairing(); // one connection: 'pair' would close a newer session's first
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 60000));
    fake::advertise(lumix::STATE_ON);
    fake::loop(1000);
    TEST_ASSERT_EQUAL(1, fake::loggedCount("link: waiting for the last connection to close (up to 6 s)"));
    TEST_ASSERT_FALSE(fake::logged("an earlier connection was still open"));
    fake::loop(6000);
    TEST_ASSERT_TRUE(fake::logged("an earlier connection was still open"));
    fake::loop(60000); // the connection closes meanwhile
    TEST_ASSERT_TRUE(fake::logged("link: connected to camera"));
}

void runPairingTests()
{
    RUN_TEST(test_pairing_pairs_a_newer_camera_and_starts_the_link);
    RUN_TEST(test_pairing_switches_to_the_older_dialect_and_waits_for_the_wifi_step);
    RUN_TEST(test_pairing_an_older_camera_takes_the_time_of_the_last_fix_when_the_gps_lost_it);
    RUN_TEST(test_pairing_a_newer_camera_takes_the_time_of_the_last_fix_when_the_gps_lost_it);
    RUN_TEST(test_pairing_tries_a_link_that_never_came_up_five_times_at_once);
    RUN_TEST(test_pairing_pauses_between_three_attempts_then_gives_up);
    RUN_TEST(test_pairing_without_a_camera_keeps_the_gps_for_another_try);
    RUN_TEST(test_pairing_leaves_no_scan_on_after_a_diag_scan_that_ended_meanwhile);
    RUN_TEST(test_pairing_keeps_the_link_off_when_asked_during_the_session);
    RUN_TEST(test_pairing_keeps_the_link_off_when_asked_during_a_session_that_pairs);
    RUN_TEST(test_pairing_puts_gps_and_scan_back_when_the_link_cannot_start_after_it);
    RUN_TEST(test_pairing_on_a_refused_link_scans_alone_at_the_normal_timing);
    RUN_TEST(test_a_pairing_on_a_refused_link_that_does_not_pair_starts_the_link_again);
    RUN_TEST(test_pairing_is_not_possible_while_the_time_zone_is_lost);
    RUN_TEST(test_pairing_starts_the_link_again_when_it_ends);
    RUN_TEST(test_an_older_pairing_lists_the_cameras_gatt_once);
    RUN_TEST(test_an_older_pairing_lists_the_gatt_of_a_camera_without_either_identifier_then_fails);
    RUN_TEST(test_a_disconnect_during_the_gatt_list_keeps_why_the_attempt_failed);
    RUN_TEST(test_three_older_attempts_with_the_gatt_list_of_a_camera_as_large_as_the_s5ii_stay_in_log);
    RUN_TEST(test_01_during_the_gatt_list_gets_the_time_at_once_and_the_list_still_ends);
    RUN_TEST(test_01_between_the_declarations_gets_the_time_at_once);
    RUN_TEST(test_a_disconnect_in_the_list_after_the_time_takes_the_card);
    RUN_TEST(test_a_list_without_an_answer_after_the_time_takes_the_card);
    RUN_TEST(test_an_att_timeout_in_the_list_after_the_time_takes_the_card);
    RUN_TEST(test_a_list_without_an_answer_ends_only_its_attempt);
    RUN_TEST(test_an_att_timeout_in_the_list_ends_only_its_attempt);
    RUN_TEST(test_a_list_that_ends_early_keeps_why_the_attempt_failed);
    RUN_TEST(test_a_refused_time_goes_on_with_the_paused_list);
    RUN_TEST(test_only_the_first_8_bytes_of_a_notification_are_logged);
    RUN_TEST(test_a_camera_that_knows_the_card_gets_the_time_before_the_gatt_list);
    RUN_TEST(test_a_refused_introduction_lists_the_gatt_before_the_attempt_ends);
    RUN_TEST(test_the_link_after_a_pairing_waits_for_the_pairings_connection_to_close);
    RUN_TEST(test_the_link_after_a_pairing_does_not_wait_forever_for_the_close);
    RUN_TEST(test_pairing_without_gps_time_gives_up_after_two_minutes);
    RUN_TEST(test_pairing_looks_two_minutes_and_says_when_the_camera_was_not_in_pairing_mode);
    RUN_TEST(test_pairing_connects_only_on_a_fresh_report);
    RUN_TEST(test_pairing_keeps_the_scan_for_its_search_only);
    RUN_TEST(test_pairing_that_cannot_be_saved_or_started_says_so);
    RUN_TEST(test_pairing_cancelled_keeps_the_gps_only_for_another_try);
    RUN_TEST(test_pairing_prepared_takes_over_the_gps);
    RUN_TEST(test_pairing_is_not_prepared_when_it_is_not_possible);
    RUN_TEST(test_pairing_puts_the_scan_back);
    RUN_TEST(test_pairing_takes_the_links_gps_over);
    RUN_TEST(test_pairing_goes_on_when_the_switch_of_dialect_finds_the_connection_open);
    RUN_TEST(test_a_list_the_softdevice_refuses_does_not_stop_the_pairing);
    RUN_TEST(test_a_paused_list_ends_with_its_attempt);
    RUN_TEST(test_pairing_an_older_camera_without_its_name_and_text);
    RUN_TEST(test_pairing_counts_only_attempts_that_reached_the_camera);
}
