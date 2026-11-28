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
}

// 'pair older' so.
void startOlderPairing()
{
    fake::gpsFix = true;
    fake::advertise(lumix::STATE_PAIRING);
    pairing::startOlder();
}

// Three attempts that each wait 300 s for the Wi-Fi step, with the pauses between them.
constexpr uint32_t THREE_ATTEMPTS_MS = 20 * 60000;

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
    startPairing();
    TEST_ASSERT_TRUE(fake::loopUntil(waitingForWifi, 30000));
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
    TEST_ASSERT_TRUE(fake::loopUntil(pairingIdle, 120000));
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
    TEST_ASSERT_TRUE(fake::kept("gatt: 0056 -w--- 8d08a420321311e68aca0002a5d5c51b"));
    TEST_ASSERT_TRUE(fake::kept("gatt: 1 service, 9 characteristics"));
    TEST_ASSERT_EQUAL(0, fake::longLines());
}

// The S5 of the tester in #2 today: neither identifier. The list says what it has before the attempt fails.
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

void runPairingTests()
{
    RUN_TEST(test_pairing_pairs_a_newer_camera_and_starts_the_link);
    RUN_TEST(test_pairing_switches_to_the_older_dialect_and_waits_for_the_wifi_step);
    RUN_TEST(test_pairing_an_older_camera_takes_the_time_of_the_last_fix_when_the_gps_lost_it);
    RUN_TEST(test_pairing_tries_a_link_that_never_came_up_five_times_at_once);
    RUN_TEST(test_pairing_pauses_between_three_attempts_then_gives_up);
    RUN_TEST(test_pairing_without_a_camera_keeps_the_gps_for_another_try);
    RUN_TEST(test_pairing_leaves_no_scan_on_after_a_diag_scan_that_ended_meanwhile);
    RUN_TEST(test_pairing_keeps_the_link_off_when_asked_during_the_session);
    RUN_TEST(test_pairing_puts_gps_and_scan_back_when_the_link_cannot_start_after_it);
    RUN_TEST(test_pairing_starts_the_link_again_when_it_ends);
    RUN_TEST(test_an_older_pairing_lists_the_cameras_gatt_once);
    RUN_TEST(test_an_older_pairing_lists_the_gatt_of_a_camera_without_either_identifier_then_fails);
    RUN_TEST(test_a_disconnect_during_the_gatt_list_keeps_why_the_attempt_failed);
    RUN_TEST(test_three_older_attempts_with_the_gatt_list_of_a_camera_as_large_as_the_s5ii_stay_in_log);
    RUN_TEST(test_01_during_the_gatt_list_gets_the_time_at_once_and_the_list_still_ends);
    RUN_TEST(test_a_camera_that_knows_the_card_gets_the_time_before_the_gatt_list);
    RUN_TEST(test_a_refused_introduction_lists_the_gatt_before_the_attempt_ends);
    RUN_TEST(test_the_link_after_a_pairing_waits_for_the_pairings_connection_to_close);
}
