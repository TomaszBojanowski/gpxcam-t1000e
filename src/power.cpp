#include "power.h"

#include <Arduino.h>
#include <nrf_sdm.h>
#include <nrf_soc.h>

#include "battery.h"
#include "battery_log.h"
#include "battery_rules.h"
#include "bluetooth.h"
#include "board.h"
#include "button.h"
#include "gps.h"
#include "link_control.h"
#include "log.h"
#include "pairing.h"
#include "sound.h"

// Sources: nRF52840 Product Specification v1.5 (PS):
//   5.3.3     System OFF: wake-up by GPIO DETECT, LPCOMP, NFC, VBUS (VBUS,DETECT) or reset;
//             the system is reset on wake-up.
//   5.3.3.1   Emulated System OFF (debugger attached): the CPU keeps running.
//   5.3.6.8   Reset table: a wake-up from System OFF does not reset GPIO or retained registers.
//   5.3.7.16  GPREGRET is a retained register.
//   6.9       PIN_CNF registers are retained; 6.9.1 LATCH: a bit cannot be cleared while
//             its pin's SENSE condition is met.
//   6.10.2    Entering System OFF while DETECT is high wakes the system at once.
// S140 SoftDevice Specification, "Peripheral runtime protection": while the SoftDevice runs,
// POWER registers can be read, but a direct write causes a HardFault; writes then go
// through its API (nrf_soc.h).

namespace {

// Adafruit nRF52 Bootloader (src/main.c, DFU_MAGIC_SKIP): with this value in GPREGRET the
// bootloader skips all DFU checks on the next start and clears GPREGRET. Meshtastic sets it
// before System OFF for the same reason (src/platform/nrf52/main-nrf52.cpp, cpuDeepSleep()).
constexpr uint32_t DFU_MAGIC_SKIP = 0x6D;

// sd_power_gpregret_set()/clr() (nrf_soc.h): register 0 is GPREGRET (8 bits); set only
// sets bits, so the register is cleared first.
constexpr uint32_t SD_GPREGRET_ID = 0;
constexpr uint32_t GPREGRET_ALL_BITS = 0xFF;

constexpr uint32_t RELEASE_TIMEOUT_MS = 5000;   // give up powering off if the button stays pressed
constexpr uint32_t SYSTEM_OFF_GRACE_MS = 1000;  // reached only in emulated System OFF
constexpr uint32_t COUNTDOWN_LOG_MS = 5000;

// LATCH clearing is retried this long before powering off is refused: once the button bit
// would not clear (open question in docs/HARDWARE.md); the refusal logs the details.
constexpr uint32_t LATCH_RETRY_MS = 100;
constexpr uint32_t LATCH_RETRY_STEP_MS = 10;

uint8_t lowBatteryReadings = 0;

bool countdown = false;
uint32_t countdownStart = 0;
uint32_t nextCountdownLog = 0;

bool buttonPressed()
{
    return digitalRead(BUTTON_PIN) == HIGH; // active high, see docs/HARDWARE.md
}

// True when the button has been released continuously for DEBOUNCE_MS within timeoutMs.
// Keeps a playing sound going while waiting.
bool waitForRelease(uint32_t timeoutMs)
{
    const uint32_t start = millis();
    bool released = false;
    uint32_t releasedAt = 0;
    while (millis() - start < timeoutMs) {
        if (buttonPressed()) {
            released = false;
        } else if (!released) {
            released = true;
            releasedAt = millis();
        } else if (millis() - releasedAt >= button::DEBOUNCE_MS) {
            return true;
        }
        sound::poll();
        delay(1);
    }
    return false;
}

// Makes the button the wake-up source: pull-down (no resistor on the board) and SENSE
// high (active high), as Meshtastic's INPUT_PULLDOWN_SENSE. Returns false if a SENSE
// condition is met right now, because System OFF would then end at once (PS 6.10.2).
bool armWakeUp()
{
    NRF_P0->DETECTMODE = GPIO_DETECTMODE_DETECTMODE_Default; // DETECT follows the pins, not LATCH
    NRF_P1->DETECTMODE = GPIO_DETECTMODE_DETECTMODE_Default;
    pinMode(BUTTON_PIN, INPUT_PULLDOWN_SENSE);

    // Writing 1 clears a LATCH bit, unless that pin still meets its SENSE condition (PS 6.9.1).
    // Retried for LATCH_RETRY_MS: on one wake-up the button bit would not clear (open question
    // in docs/HARDWARE.md); the values below go to the log to find out why.
    const uint32_t latchBefore = NRF_P0->LATCH;
    const uint32_t start = millis();
    uint32_t latchP0 = 0;
    uint32_t latchP1 = 0;
    for (;;) {
        NRF_P0->LATCH = 0xFFFFFFFF;
        NRF_P1->LATCH = 0xFFFFFFFF;
        latchP0 = NRF_P0->LATCH;
        latchP1 = NRF_P1->LATCH;
        if ((latchP0 == 0 && latchP1 == 0) || millis() - start >= LATCH_RETRY_MS)
            break;
        delay(LATCH_RETRY_STEP_MS);
    }
    if (latchP0 != 0 || latchP1 != 0) {
        const uint32_t pinConfig = NRF_P0->PIN_CNF[g_ADigitalPinMap[BUTTON_PIN]];
        const int level = digitalRead(BUTTON_PIN);
        pinMode(BUTTON_PIN, INPUT_PULLDOWN); // sensing off again
        logger::line("power: off cancelled: LATCH P0 0x%08lx->0x%08lx P1 0x%08lx, button %d, PIN_CNF 0x%08lx",
                     (unsigned long)latchBefore, (unsigned long)latchP0, (unsigned long)latchP1, level,
                     (unsigned long)pinConfig);
        return false;
    }
    if (latchBefore != 0)
        logger::line("power: LATCH P0 0x%08lx cleared after %lu ms", (unsigned long)latchBefore,
                     (unsigned long)(millis() - start));
    return true;
}

bool softDeviceEnabled()
{
    uint8_t enabled = 0;
    sd_softdevice_is_enabled(&enabled); // also valid while it is disabled (as in the core's flash_nrf5x.c)
    return enabled != 0;
}

// Tells the bootloader to skip its DFU checks on the next start and enters System OFF.
// Returns only in emulated System OFF (PS 5.3.3.1).
void powerDown()
{
    if (softDeviceEnabled()) {
        sd_power_gpregret_clr(SD_GPREGRET_ID, GPREGRET_ALL_BITS);
        sd_power_gpregret_set(SD_GPREGRET_ID, DFU_MAGIC_SKIP);
        sd_power_system_off();
    } else {
        NRF_POWER->GPREGRET = DFU_MAGIC_SKIP;
        NRF_POWER->SYSTEMOFF = POWER_SYSTEMOFF_SYSTEMOFF_Enter;
    }
    __DSB();
}

bool refuseWithUsb()
{
    if (!battery::usbPowered())
        return false;
    logger::line("power: off refused: USB connected - unplug the cable first");
    return true;
}

// The only place that enters System OFF. The checks run right before entering. A press
// after them wakes the chip at once (PS 6.10.2); a cable plugged in within those few
// microseconds does not (VBUS wakes only when it rises during System OFF, PS 5.3.2), so
// the cable would have to be plugged in again - the button still works. lowBatteryMv: the
// reading of a low-battery power-off, for its battery log entry once it goes ahead; else 0.
void enterSystemOff(uint32_t lowBatteryMv = 0)
{
    if (refuseWithUsb())
        return;
    // LATCH cannot be cleared while the button is pressed (PS 6.9.1): a hold that switched the card on may still
    // last when a low battery powers it off at once at start. So wait for the release, before anything stops.
    if (!waitForRelease(RELEASE_TIMEOUT_MS)) {
        logger::line("power: off cancelled: button still pressed after %lu s",
                     (unsigned long)(RELEASE_TIMEOUT_MS / 1000));
        return;
    }
    board::led(false); // the pin configuration survives System OFF (PS 6.9, as P0.08's): lit, it drains the cell
    const bool linkWasOn = link_control::active();
    pairing::stop(false);        // closes a camera connection, does not resume the link
    link_control::stop(false);   // closes a camera connection, GPS off
    bluetooth::scanOff();        // the radio must be idle
    gps::off();           // a running GPS would draw milliamps in System OFF
    if (!armWakeUp()) {
        if (linkWasOn)
            link_control::start(); // the card stays on: back to the camera, with the GPS and the scan
        return;
    }
    if (lowBatteryMv != 0)
        battery_log::addPowerOffEntry(lowBatteryMv);
    battery_log::save(); // its entries in RAM; with the radio idle the flash write is quick

    // Nothing else runs at this point: the sound has ended (PWM stopped), SAADC and SPI
    // are idle, so no EasyDMA transfer is in progress (PS 5.3.3). The radio is idle too:
    // pairing, link and scanning were stopped above.
    powerDown();

    // Reached only in emulated System OFF (PS 5.3.3.1). Instead of an endless loop,
    // restart after a moment; GPREGRET makes the bootloader start the program directly.
    delay(SYSTEM_OFF_GRACE_MS);
    NVIC_SystemReset();
}

#ifdef GPXCAM_TEST_COMMANDS
bool offTestArmed = false;
uint32_t offTestStart = 0;

void pollOffTest()
{
    if (!offTestArmed)
        return;
    if (!battery::usbPowered()) {
        offTestArmed = false;
        board::led(true); // as the LED pattern may have left it when the battery check powers off
        enterSystemOff();
    } else if (millis() - offTestStart >= power::OFF_TEST_WAIT_MS) {
        offTestArmed = false;
        logger::line("power: TEST cancelled - the cable stayed in");
    }
}
#endif

} // namespace

namespace power {

void handleWakeUp()
{
    if ((readResetReason() & POWER_RESETREAS_OFF_Msk) == 0)
        return; // not woken by the button: normal start
    if (battery::usbPowered())
        return; // cable connected: stay on

    pinMode(BUTTON_PIN, INPUT_PULLDOWN);
    // millis() counts from the start of the program; the time before it (about 0.5 s, the
    // 32 kHz crystal start, docs/HARDWARE.md) is not counted. A release before WAKE_HOLD_MS
    // means a short press: back to System OFF, silently. If that is refused, the start
    // simply continues.
    const uint32_t now = millis();
    if (now < WAKE_HOLD_MS && waitForRelease(WAKE_HOLD_MS - now)) {
        // The radio may have woken while the pins were floating. If it does not confirm
        // sleep, start normally instead (the error shows in the log) rather than leave
        // it awake in System OFF.
        if (board::sleepRadio())
            enterSystemOff();
        logger::line("power: short wake-up press, but powering off failed - the card starts");
    }
}

void checkBattery(uint32_t millivolts, bool usb, bool atStart)
{
    if (!battery_rules::powerOffForLowBattery(millivolts, usb, atStart, &lowBatteryReadings))
        return;
    logger::line("power: battery %lu mV, below %lu mV - powering off to protect it", (unsigned long)millivolts,
                 (unsigned long)battery_rules::LOW_MV);
    sound::playRefuse(sound::Kind::Event);
    sound::playToEnd();
    enterSystemOff(millivolts); // refuses with USB, then the card simply goes on
}

void startCountdown()
{
    countdown = true;
    countdownStart = millis();
    nextCountdownLog = countdownStart + COUNTDOWN_LOG_MS;
    logger::line("power: off in %lu s - unplug the USB cable now (with USB it will be refused);"
                 " a short press cancels", (unsigned long)(OFF_COUNTDOWN_MS / 1000));
}

void cancelCountdown()
{
    if (!countdown)
        return;
    countdown = false;
    logger::line("power: off cancelled");
}

bool countdownActive()
{
    return countdown;
}

void poll()
{
#ifdef GPXCAM_TEST_COMMANDS
    pollOffTest();
#endif
    if (!countdown)
        return;
    const uint32_t elapsed = millis() - countdownStart;
    if (elapsed >= OFF_COUNTDOWN_MS) {
        countdown = false;
        if (buttonPressed()) // a press meant to cancel, still held
            logger::line("power: off cancelled: button pressed");
        else
            powerOff();
        return;
    }
    if ((int32_t)(millis() - nextCountdownLog) >= 0) {
        nextCountdownLog += COUNTDOWN_LOG_MS;
        logger::line("power: off in %lu s", (unsigned long)((OFF_COUNTDOWN_MS - elapsed + 999) / 1000));
    }
}

void powerOff()
{
    countdown = false;
    if (refuseWithUsb()) {
        sound::playRefuse(sound::Kind::HoldAnswer);
        return;
    }
    sound::playShutdown();
    sound::playToEnd();
    enterSystemOff(); // waits for the button's release
    sound::playRefuse(sound::Kind::HoldAnswer); // reached only when enterSystemOff() refused
}

#ifdef GPXCAM_TEST_COMMANDS
void armOffTest()
{
    offTestArmed = true;
    offTestStart = millis();
    logger::line("power: TEST - unplug the cable within %lu s: the LED lights, the card powers off as at a low battery",
                 (unsigned long)(OFF_TEST_WAIT_MS / 1000));
}
#endif

} // namespace power
