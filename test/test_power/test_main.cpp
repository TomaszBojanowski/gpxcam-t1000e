// Host tests of power.cpp, the decisions of powering off and of a wake-up by the button, on fake registers and a fake
// card around it (fake_power.h): pio test -e native_power. Each test starts with the card on, its link running.
#include <unity.h>

#include <Arduino.h>

#include "fake_power.h"
#include "power.h"

using namespace fake_power;

namespace {

constexpr uint32_t DFU_MAGIC_SKIP = 0x6D; // power.cpp: the bootloader then starts the program at once

bool wentOff()
{
    return systemOff || fakePower.SYSTEMOFF == POWER_SYSTEMOFF_SYSTEMOFF_Enter;
}

// Woken from System OFF by the button: the pin keeps its SENSE configuration from before (PS 6.9).
void wokenByTheButton()
{
    resetReason = POWER_RESETREAS_OFF_Msk;
    sensing = true;
}

void runCountdown(uint32_t untilMs)
{
    while (nowMs < untilMs) {
        delay(100);
        power::poll();
    }
}

} // namespace

void setUp()
{
    fake_power::reset();
}

void tearDown()
{
    if (Unity.CurrentTestFailed)
        printLog();
}

void test_a_start_not_from_system_off_is_a_normal_start()
{
    releaseAtMs = 150;
    power::handleWakeUp();
    TEST_ASSERT_FALSE(wentOff());
}

void test_a_wake_up_with_the_cable_stays_on()
{
    wokenByTheButton();
    usb = true;
    releaseAtMs = 150;
    power::handleWakeUp();
    TEST_ASSERT_FALSE(wentOff());
    TEST_ASSERT_FALSE(logged("power:")); // a normal start, not a refused power-off
}

// A release within WAKE_HOLD_MS is a short press: back to System OFF, silently, the bootloader told to start at once.
void test_a_short_wake_up_press_goes_back_to_system_off_silently()
{
    wokenByTheButton();
    releaseAtMs = 150;
    power::handleWakeUp();
    TEST_ASSERT_TRUE(wentOff());
    TEST_ASSERT_EQUAL_HEX32(DFU_MAGIC_SKIP, gpregret);
    TEST_ASSERT_TRUE(sounds.empty());
    TEST_ASSERT_FALSE(ledOn);
}

void test_a_wake_up_press_held_starts_the_card()
{
    wokenByTheButton();
    releaseAtMs = 2000;
    power::handleWakeUp();
    TEST_ASSERT_FALSE(wentOff());
    TEST_ASSERT_TRUE(nowMs < power::WAKE_HOLD_MS + 10);
    TEST_ASSERT_FALSE(sensing); // the button read as a plain input again
}

// A start that took longer than WAKE_HOLD_MS before the check: a hold, not a short press.
void test_a_wake_up_checked_after_the_hold_time_starts_the_card()
{
    wokenByTheButton();
    nowMs = power::WAKE_HOLD_MS + 100;
    releaseAtMs = nowMs + 100;
    power::handleWakeUp();
    TEST_ASSERT_FALSE(wentOff());
}

void test_a_short_press_with_a_radio_that_does_not_sleep_starts_the_card()
{
    wokenByTheButton();
    releaseAtMs = 150;
    radioSleeps = false;
    power::handleWakeUp();
    TEST_ASSERT_FALSE(wentOff());
    TEST_ASSERT_TRUE(logged("power: short wake-up press, but powering off failed - the card starts"));
}

void test_power_off_is_refused_with_the_cable()
{
    usb = true;
    power::powerOff();
    TEST_ASSERT_FALSE(wentOff());
    TEST_ASSERT_TRUE(logged("power: off refused: USB connected - unplug the cable first"));
    TEST_ASSERT_EQUAL(1, (int)sounds.size());
    TEST_ASSERT_EQUAL_STRING("refuse hold", sounds[0].c_str());
    TEST_ASSERT_TRUE(linkActive);
}

// Everything that would draw current or keep the radio busy stops; the button becomes the wake-up.
void test_power_off_stops_everything_and_arms_the_button()
{
    power::powerOff();
    TEST_ASSERT_TRUE(wentOff());
    TEST_ASSERT_EQUAL_STRING("shutdown", sounds[0].c_str());
    TEST_ASSERT_FALSE(ledOn);
    TEST_ASSERT_TRUE(pairingStopped);
    TEST_ASSERT_FALSE(linkActive);
    TEST_ASSERT_FALSE(gpsOn);
    TEST_ASSERT_FALSE(scanning);
    TEST_ASSERT_TRUE(wakeArmed);
    TEST_ASSERT_FALSE(soundPlayingAtOff); // the melody played to its end: its PWM stopped
    TEST_ASSERT_TRUE(batteryLogSaved);
    TEST_ASSERT_EQUAL_HEX32(DFU_MAGIC_SKIP, gpregret);
    TEST_ASSERT_EQUAL(1, resets); // emulated System OFF (a debugger): a restart after a moment
    TEST_ASSERT_TRUE(resetAtMs >= systemOffAtMs + 1000);
}

// A GPS kept on without the link (for a pairing) goes off too.
void test_power_off_switches_off_a_gps_running_without_the_link()
{
    linkActive = false;
    power::powerOff();
    TEST_ASSERT_TRUE(wentOff());
    TEST_ASSERT_FALSE(gpsOn);
}

void test_power_off_waits_for_the_buttons_release()
{
    releaseAtMs = 2000;
    power::powerOff();
    TEST_ASSERT_TRUE(wentOff());
    TEST_ASSERT_TRUE(systemOffAtMs >= 2000);
    TEST_ASSERT_TRUE(ledOffAtMs >= 2000);
}

// A bounce of the contact after the release: the release counts once it has lasted DEBOUNCE_MS (50 ms).
void test_power_off_waits_out_a_bounce_of_the_button()
{
    releaseAtMs = 1000;
    presses = {{1010, 1030}};
    power::powerOff();
    TEST_ASSERT_TRUE(wentOff());
    TEST_ASSERT_TRUE(systemOffAtMs >= 1080);
}

// Held for more than 5 s: nothing stops, the card stays on as it was.
void test_power_off_is_cancelled_when_the_button_stays_pressed()
{
    releaseAtMs = 60000;
    power::powerOff();
    TEST_ASSERT_FALSE(wentOff());
    TEST_ASSERT_TRUE(logged("power: off cancelled: button still pressed after 5 s"));
    TEST_ASSERT_EQUAL_STRING("refuse hold", sounds.back().c_str());
    TEST_ASSERT_TRUE(linkActive);
    TEST_ASSERT_TRUE(ledOn);
}

// The button's LATCH bit that does not clear (the open question in docs/HARDWARE.md): no System OFF, which would end
// at once; the details go to the log, and a link that was on starts again.
void test_a_latch_that_does_not_clear_cancels_and_gives_the_link_back()
{
    latchStuck = true;
    power::powerOff();
    TEST_ASSERT_FALSE(wentOff());
    TEST_ASSERT_TRUE(logged("power: off cancelled: LATCH P0 0x00000040->0x00000040"));
    TEST_ASSERT_FALSE(sensing);
    TEST_ASSERT_TRUE(linkActive);
    TEST_ASSERT_EQUAL(1, linkStarts);
    TEST_ASSERT_EQUAL_STRING("refuse hold", sounds.back().c_str());
}

void test_a_latch_left_from_a_press_is_cleared_and_logged()
{
    fakeP0.LATCH.value = 1u << BUTTON_PIN;
    fakeP1.LATCH.value = 1u << 3; // another pin's, on the second port
    power::powerOff();
    TEST_ASSERT_TRUE(wentOff());
    TEST_ASSERT_TRUE(logged("power: LATCH P0 0x00000040 cleared after 0 ms"));
}

// A LATCH bit that clears only after a few retries (within 100 ms): powered off, with the time in the log.
void test_a_latch_that_clears_after_retries_powers_off()
{
    latchClearsAtMs = 120; // 50 ms of the release's debounce, then a few tries 10 ms apart
    power::powerOff();
    TEST_ASSERT_TRUE(wentOff());
    TEST_ASSERT_TRUE(logged("power: LATCH P0 0x00000040 cleared after "));
    TEST_ASSERT_FALSE(logged("cleared after 0 ms"));
}

void test_without_the_softdevice_the_power_register_is_written()
{
    softDevice = false;
    power::powerOff();
    TEST_ASSERT_FALSE(systemOff);
    TEST_ASSERT_EQUAL_HEX32(DFU_MAGIC_SKIP, fakePower.GPREGRET);
    TEST_ASSERT_EQUAL(POWER_SYSTEMOFF_SYSTEMOFF_Enter, fakePower.SYSTEMOFF);
}

// At start one low reading is enough; while working two in a row (battery_rules.h). The battery log gets its entry.
void test_a_low_battery_powers_off_with_its_battery_log_entry()
{
    power::checkBattery(3300, false, true);
    TEST_ASSERT_TRUE(wentOff());
    TEST_ASSERT_TRUE(logged("power: battery 3300 mV, below 3400 mV - powering off to protect it"));
    TEST_ASSERT_EQUAL_STRING("refuse event", sounds[0].c_str());
    TEST_ASSERT_FALSE(soundPlayingAtOff);
    TEST_ASSERT_EQUAL(1, (int)powerOffEntries.size());
    TEST_ASSERT_EQUAL(3300, powerOffEntries[0]);
    fake_power::reset();
    power::checkBattery(3900, false, false); // working, the battery good
    power::checkBattery(3350, false, false);
    TEST_ASSERT_FALSE(wentOff());
    power::checkBattery(3350, false, false);
    TEST_ASSERT_TRUE(wentOff());
}

void test_a_low_battery_with_the_cable_goes_on()
{
    usb = true;
    power::checkBattery(3300, true, true);
    TEST_ASSERT_FALSE(wentOff());
    TEST_ASSERT_TRUE(powerOffEntries.empty());
}

// The hold that switched the card on may last past the low reading at start (about 1.4 s in): it is waited for.
void test_a_low_battery_at_start_waits_for_the_button_that_switched_the_card_on()
{
    nowMs = 1400;
    releaseAtMs = 3000;
    power::checkBattery(3300, false, true);
    TEST_ASSERT_TRUE(wentOff());
    TEST_ASSERT_TRUE(systemOffAtMs >= 3000);
    TEST_ASSERT_FALSE(logged("LATCH"));
}

void test_the_countdown_logs_and_powers_off_after_15_s()
{
    nowMs = 5000; // the countdown counts from its own start
    power::startCountdown();
    TEST_ASSERT_TRUE(logged("power: off in 15 s - unplug the USB cable now"));
    runCountdown(5000 + power::OFF_COUNTDOWN_MS - 100);
    TEST_ASSERT_TRUE(logged("power: off in 10 s"));
    TEST_ASSERT_TRUE(logged("power: off in 5 s"));
    TEST_ASSERT_EQUAL(3, loggedCount("power: off in "));
    TEST_ASSERT_FALSE(wentOff());
    runCountdown(5000 + power::OFF_COUNTDOWN_MS + 100);
    TEST_ASSERT_TRUE(wentOff());
    TEST_ASSERT_FALSE(power::countdownActive());
}

void test_a_short_press_cancels_the_countdown()
{
    power::cancelCountdown(); // no countdown: nothing to cancel
    TEST_ASSERT_FALSE(logged("power: off cancelled"));
    power::startCountdown();
    TEST_ASSERT_TRUE(power::countdownActive());
    power::cancelCountdown();
    TEST_ASSERT_TRUE(logged("power: off cancelled"));
    runCountdown(2 * power::OFF_COUNTDOWN_MS);
    TEST_ASSERT_FALSE(wentOff());
}

// A hold of the button powers off at once, also during a countdown, which ends with it even when refused.
void test_a_power_off_during_the_countdown_ends_it()
{
    power::startCountdown();
    usb = true;
    power::powerOff();
    TEST_ASSERT_FALSE(power::countdownActive());
}

// A press meant to cancel, still held when the countdown ends: no power-off.
void test_the_countdown_ends_without_powering_off_while_the_button_is_held()
{
    power::startCountdown();
    releaseAtMs = 20000;
    runCountdown(power::OFF_COUNTDOWN_MS + 100);
    TEST_ASSERT_TRUE(logged("power: off cancelled: button pressed"));
    runCountdown(30000); // let go later: the countdown is over
    TEST_ASSERT_FALSE(wentOff());
}

int main(int, char **)
{
    UNITY_BEGIN();
    RUN_TEST(test_a_start_not_from_system_off_is_a_normal_start);
    RUN_TEST(test_a_wake_up_with_the_cable_stays_on);
    RUN_TEST(test_a_short_wake_up_press_goes_back_to_system_off_silently);
    RUN_TEST(test_a_wake_up_press_held_starts_the_card);
    RUN_TEST(test_a_wake_up_checked_after_the_hold_time_starts_the_card);
    RUN_TEST(test_a_short_press_with_a_radio_that_does_not_sleep_starts_the_card);
    RUN_TEST(test_power_off_is_refused_with_the_cable);
    RUN_TEST(test_power_off_stops_everything_and_arms_the_button);
    RUN_TEST(test_power_off_switches_off_a_gps_running_without_the_link);
    RUN_TEST(test_power_off_waits_for_the_buttons_release);
    RUN_TEST(test_power_off_waits_out_a_bounce_of_the_button);
    RUN_TEST(test_power_off_is_cancelled_when_the_button_stays_pressed);
    RUN_TEST(test_a_latch_that_does_not_clear_cancels_and_gives_the_link_back);
    RUN_TEST(test_a_latch_left_from_a_press_is_cleared_and_logged);
    RUN_TEST(test_a_latch_that_clears_after_retries_powers_off);
    RUN_TEST(test_without_the_softdevice_the_power_register_is_written);
    RUN_TEST(test_a_low_battery_powers_off_with_its_battery_log_entry);
    RUN_TEST(test_a_low_battery_with_the_cable_goes_on);
    RUN_TEST(test_a_low_battery_at_start_waits_for_the_button_that_switched_the_card_on);
    RUN_TEST(test_the_countdown_logs_and_powers_off_after_15_s);
    RUN_TEST(test_a_short_press_cancels_the_countdown);
    RUN_TEST(test_a_power_off_during_the_countdown_ends_it);
    RUN_TEST(test_the_countdown_ends_without_powering_off_while_the_button_is_held);
    return UNITY_END();
}
