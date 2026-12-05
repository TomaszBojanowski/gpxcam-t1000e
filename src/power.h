// Powering off (nRF52840 System OFF) and the start after a wake-up.
//
// Safety rules:
//  - System OFF is entered in one place only, enterSystemOff(), and never with USB
//    connected: with a cable the card always stays on and reachable over USB.
//  - Wake-up sources in System OFF: the button (GPIO SENSE) and VBUS (plugging the
//    cable in), which the nRF52840 always provides. The button must be held about 1 s.
//  - Before System OFF the bootloader is told to skip its DFU checks on the next start.
#pragma once

#include <stdint.h>

namespace power {

// Hold needed to switch the card on with the button, in program time (millis()). The aim
// is a hold of about 1 s. millis() starts only when the 32 kHz crystal runs, about 0.5 s
// after the press (measured: a hold of "1 s" ended at 500 ms of program time;
// docs/HARDWARE.md), so 400 ms of program time is a hold of about 0.9 s.
constexpr uint32_t WAKE_HOLD_MS = 400;

// Countdown of the 'off' command, long enough to unplug the cable.
constexpr uint32_t OFF_COUNTDOWN_MS = 15000;

// Call with every battery reading (at start and every 60 s). Below 3.40 V on the battery
// (battery_rules.h) the card logs it, plays two clicks and enters System OFF once the button is
// released, with a battery log entry once it does. Never with USB connected: then it starts
// normally and charges.
void checkBattery(uint32_t millivolts, bool usb, bool atStart);

// Call in setup() right after watchdog::begin() and before board::sleepRadio(). After a
// wake-up by the button without USB, the button must still be held at WAKE_HOLD_MS of
// program time; a shorter press sends the card straight back to System OFF (the radio
// is put to sleep first). Returns when the start continues.
void handleWakeUp();

// Starts the 'off' countdown; powerOff() runs when it ends.
void startCountdown();
void cancelCountdown();
bool countdownActive();

// Runs the countdown. Call from loop().
void poll();

// Plays the shutdown melody, waits for the button to be released and enters
// System OFF. Returns, with a log line and the refusal sound (two clicks), only
// when powering off is refused: USB connected, button still pressed, or a
// wake-up condition already active (then a link that was on goes on).
void powerOff();

#ifdef GPXCAM_TEST_COMMANDS
// Test builds only ('diag off yes'): once the cable is out, within OFF_TEST_WAIT_MS, lights the LED and
// enters System OFF as a low-battery power-off does, without its battery log entry: the LED must be dark.
constexpr uint32_t OFF_TEST_WAIT_MS = 60000;
void armOffTest();
#endif

} // namespace power
