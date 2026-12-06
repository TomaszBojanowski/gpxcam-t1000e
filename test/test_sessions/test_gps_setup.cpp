// gps_setup: after each power-on of the GPS (Quectel/Airoha PAIR commands, gps_setup.cpp) the card sets GGA and RMC
// every fix and nothing else, four constellations, and keeps the GPS CPU awake; it waits a limited time for each
// reply, tries three times, and goes on. The settings stay in the GPS's RAM: $PAIR513 (to its flash) is never sent.
#include <unity.h>

#include <stdio.h>

#include "fake.h"
#include "gps_setup.h"

namespace {

constexpr uint32_t BOOT_MS = 3000;  // gps_setup.cpp: BOOT_TIMEOUT_MS
constexpr uint32_t REPLY_MS = 1000; // REPLY_TIMEOUT_MS

// The GPS sends a sentence ("PAIR011,001"), with its checksum.
void gpsSays(const char *body)
{
    unsigned char sum = 0;
    for (const char *c = body; *c != '\0'; c++)
        sum ^= (unsigned char)*c;
    char sentence[96];
    snprintf(sentence, sizeof(sentence), "$%s*%02X", body, sum);
    gps_setup::handleSentence(sentence);
}

void wait(uint32_t ms)
{
    for (uint32_t waited = 0; waited < ms; waited += 10) {
        fake::advance(10);
        gps_setup::poll();
    }
}

int sent(const char *body)
{
    int count = 0;
    for (const std::string &command : fake::gpsCommands)
        count += command == body;
    return count;
}

const std::string &lastSent()
{
    static const std::string none;
    return fake::gpsCommands.empty() ? none : fake::gpsCommands.back();
}

// The output rates of all ten NMEA types (GGA GLL GSA GSV RMC VTG ZDA GRS GST GNS), as $PAIR063 replies.
void ratesAre(const long rates[10])
{
    for (int type = 0; type < 10; type++) {
        char body[32];
        snprintf(body, sizeof(body), "PAIR063,%d,%ld", type, rates[type]);
        gpsSays(body);
    }
}

constexpr long WANTED[10] = {1, 0, 0, 0, 1, 0, 0, 0, 0, 0};

void expectNeverSaved()
{
    for (const std::string &command : fake::gpsCommands)
        TEST_ASSERT_FALSE_MESSAGE(command.rfind("PAIR513", 0) == 0, "$PAIR513 sent");
}

} // namespace

void test_gps_setup_sets_what_differs_and_keeps_the_gps_awake()
{
    gps_setup::begin();
    gpsSays("PAIR011,001");
    TEST_ASSERT_EQUAL_STRING("PAIR063,-1", lastSent().c_str());
    const long rates[10] = {1, 1, 0, 1, 1, 0, 0, 0, 0, 0}; // GLL and GSV on, as Seeed's firmware leaves them
    ratesAre(rates);
    TEST_ASSERT_EQUAL_STRING("PAIR062,1,0", lastSent().c_str());
    gpsSays("PAIR001,062,1"); // in progress: wait for the result
    TEST_ASSERT_EQUAL_STRING("PAIR062,1,0", lastSent().c_str());
    gpsSays("PAIR001,062,0");
    TEST_ASSERT_EQUAL_STRING("PAIR062,3,0", lastSent().c_str());
    gpsSays("PAIR001,062,0");
    TEST_ASSERT_TRUE(fake::kept("gps: 2 NMEA output rates changed"));
    TEST_ASSERT_EQUAL_STRING("PAIR067", lastSent().c_str());
    gpsSays("PAIR067,1,1,1,1,0,0");
    TEST_ASSERT_EQUAL_STRING("PAIR382,1", lastSent().c_str());
    gpsSays("PAIR001,382,0");
    TEST_ASSERT_TRUE(fake::logged("gps: setup done - GPS CPU kept awake ($PAIR382,1)"));
    TEST_ASSERT_EQUAL_STRING("setup done", gps_setup::stateText());
    TEST_ASSERT_EQUAL(0, sent("PAIR066,1,1,1,1,0,0"));
    expectNeverSaved();
}

// Without the startup message the card goes on after 3 s; without replies it tries three times, then goes on.
void test_gps_setup_goes_on_without_replies()
{
    gps_setup::begin();
    wait(BOOT_MS);
    TEST_ASSERT_TRUE(fake::kept("gps: no startup message, continuing"));
    wait(3 * REPLY_MS);
    TEST_ASSERT_EQUAL(3, sent("PAIR063,-1"));
    TEST_ASSERT_TRUE(fake::kept("gps: no reply to $PAIR063, output rates left as they are"));
    wait(3 * REPLY_MS);
    TEST_ASSERT_EQUAL(3, sent("PAIR067"));
    TEST_ASSERT_TRUE(fake::logged("gps: setup done - no reply to $PAIR067, constellations left as they are"));
    const size_t commands = fake::gpsCommands.size();
    wait(10 * REPLY_MS);
    TEST_ASSERT_EQUAL(commands, fake::gpsCommands.size());
    expectNeverSaved();
}

void test_gps_setup_tries_a_rate_three_times_and_reports_a_refused_one()
{
    gps_setup::begin();
    gpsSays("PAIR011,001");
    const long rates[10] = {0, 0, 0, 1, 1, 0, 0, 0, 0, 0}; // GGA off, GSV on
    ratesAre(rates);
    TEST_ASSERT_EQUAL_STRING("PAIR062,0,1", lastSent().c_str());
    wait(3 * REPLY_MS);
    TEST_ASSERT_EQUAL(3, sent("PAIR062,0,1"));
    TEST_ASSERT_TRUE(fake::kept("gps: no reply to $PAIR062 for GGA"));
    TEST_ASSERT_EQUAL_STRING("PAIR062,3,0", lastSent().c_str());
    gpsSays("PAIR001,062,3");
    TEST_ASSERT_TRUE(fake::kept("gps: $PAIR062 for GSV failed (result 3)"));
    TEST_ASSERT_EQUAL_STRING("PAIR067", lastSent().c_str());
    expectNeverSaved();
}

// Other constellations: $PAIR066 once (the GPS restarts), then a check; still different, they are left as they are.
void test_gps_setup_sets_the_constellations_once()
{
    gps_setup::begin();
    gpsSays("PAIR011,001");
    ratesAre(WANTED);
    TEST_ASSERT_EQUAL_STRING("PAIR067", lastSent().c_str());
    gpsSays("PAIR067,1,1,0,1,0,0"); // Galileo off
    TEST_ASSERT_EQUAL_STRING("PAIR066,1,1,1,1,0,0", lastSent().c_str());
    TEST_ASSERT_TRUE(fake::kept("gps: setting constellations GPS+GLONASS+Galileo+BeiDou (the GPS restarts)"));
    gpsSays("PAIR001,066,0");
    gpsSays("PAIR011,001");
    TEST_ASSERT_EQUAL_STRING("PAIR067", lastSent().c_str());
    gpsSays("PAIR067,1,1,0,1,0,0");
    TEST_ASSERT_EQUAL(1, sent("PAIR066,1,1,1,1,0,0"));
    TEST_ASSERT_TRUE(fake::logged("constellations still differ after $PAIR066, left as they are"));
    expectNeverSaved();
}

// The acknowledgement of $PAIR066 may be lost in the restart: the startup message goes on with the check.
void test_gps_setup_goes_on_after_a_restart_without_its_acknowledgement()
{
    gps_setup::begin();
    gpsSays("PAIR011,001");
    ratesAre(WANTED);
    gpsSays("PAIR067,0,1,1,1,0,0");
    wait(REPLY_MS);
    gpsSays("PAIR011,001");
    TEST_ASSERT_EQUAL_STRING("PAIR067", lastSent().c_str());
    gpsSays("PAIR067,1,1,1,1,0,0");
    TEST_ASSERT_EQUAL_STRING("PAIR382,1", lastSent().c_str());
    expectNeverSaved();
}

// A reply out of its range is ignored: the step waits for its retry.
void test_gps_setup_ignores_a_malformed_reply()
{
    gps_setup::begin();
    gpsSays("PAIR011,001");
    gpsSays("PAIR063,12,1"); // no such type
    gpsSays("PAIR063,0,99"); // GGA at a rate above 20
    for (int type = 1; type < 10; type++) {
        char body[32];
        snprintf(body, sizeof(body), "PAIR063,%d,%ld", type, WANTED[type]);
        gpsSays(body);
    }
    TEST_ASSERT_EQUAL_STRING("PAIR063,-1", lastSent().c_str()); // GGA still unknown: no rate set
    TEST_ASSERT_EQUAL(1, sent("PAIR063,-1"));
    wait(REPLY_MS);
    TEST_ASSERT_EQUAL(2, sent("PAIR063,-1"));
    ratesAre(WANTED);
    gpsSays("PAIR067,1,x,1,1,0,0");
    TEST_ASSERT_EQUAL_STRING("PAIR067", lastSent().c_str());
    expectNeverSaved();
}

// The GPS switched off during the setup: nothing more is sent.
void test_gps_setup_stops_with_the_gps()
{
    gps_setup::begin();
    gpsSays("PAIR011,001");
    gps_setup::stop();
    const size_t commands = fake::gpsCommands.size();
    wait(10 * REPLY_MS);
    ratesAre(WANTED);
    TEST_ASSERT_EQUAL(commands, fake::gpsCommands.size());
    TEST_ASSERT_EQUAL_STRING("setup idle", gps_setup::stateText());
}

void runGpsSetupTests()
{
    RUN_TEST(test_gps_setup_sets_what_differs_and_keeps_the_gps_awake);
    RUN_TEST(test_gps_setup_goes_on_without_replies);
    RUN_TEST(test_gps_setup_tries_a_rate_three_times_and_reports_a_refused_one);
    RUN_TEST(test_gps_setup_sets_the_constellations_once);
    RUN_TEST(test_gps_setup_goes_on_after_a_restart_without_its_acknowledgement);
    RUN_TEST(test_gps_setup_ignores_a_malformed_reply);
    RUN_TEST(test_gps_setup_stops_with_the_gps);
}
