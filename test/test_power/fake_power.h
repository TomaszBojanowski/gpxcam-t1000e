// The card around power.cpp in its host tests: the clock, the button, the cable, the reset reason, and what the card
// did (System OFF, the LED, the link, the GPS, sounds), each with the test clock's time.
#pragma once

#include <stdint.h>

#include <string>
#include <vector>

namespace fake_power {

extern uint32_t nowMs;
extern uint32_t releaseAtMs; // the button is pressed before this time (0: never pressed)
struct Press {
    uint32_t fromMs, untilMs;
};
extern std::vector<Press> presses; // more presses, as a bouncing contact gives them
extern bool usb;
extern uint32_t resetReason;
extern bool softDevice;   // enabled
extern bool radioSleeps;  // board::sleepRadio() confirms
extern bool latchStuck;   // the button's LATCH bit does not clear even when released (the open question)
extern uint32_t latchClearsAtMs; // ... or not before this time

// What the card did.
extern bool systemOff;    // through the SoftDevice or the POWER register
extern uint32_t systemOffAtMs;
extern uint32_t gpregret;
extern int resets;        // NVIC_SystemReset()
extern bool ledOn;
extern uint32_t ledOffAtMs;
extern bool linkActive;
extern int linkStarts;
extern bool gpsOn;
extern bool scanning;
extern bool pairingStopped;
extern std::vector<std::string> sounds; // "refuse event", "refuse hold", "shutdown"
extern std::vector<uint32_t> powerOffEntries; // battery log, in mV
extern bool sensing; // the button pin has SENSE on
extern bool wakeArmed;          // at System OFF: SENSE on, DETECT from the pins on both ports
extern bool soundPlayingAtOff;  // at System OFF a sound still played (its PWM running)
extern bool batteryLogSaved;
extern uint32_t resetAtMs;
extern bool soundPlaying;

int loggedCount(const char *part);
bool logged(const char *part);
void printLog();
void reset();

} // namespace fake_power
