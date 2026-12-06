#include "fake_power.h"

#include "log.h" // before the system headers: their LINE_MAX macro would break logger::LINE_MAX

#include <stdarg.h>
#include <stdio.h>

#include <Arduino.h>
#include <nrf_sdm.h>
#include <nrf_soc.h>

#include "battery.h"
#include "battery_log.h"
#include "bluetooth.h"
#include "board.h"
#include "gps.h"
#include "link_control.h"
#include "pairing.h"
#include "sound.h"

namespace fake_power {

uint32_t nowMs = 0;
uint32_t releaseAtMs = 0;
bool usb = false;
uint32_t resetReason = 0;
bool softDevice = true;
bool radioSleeps = true;
bool latchStuck = false;
bool systemOff = false;
uint32_t systemOffAtMs = 0;
uint32_t gpregret = 0;
int resets = 0;
bool ledOn = false;
uint32_t ledOffAtMs = 0;
bool linkActive = false;
int linkStarts = 0;
bool gpsOn = false;
bool scanning = false;
bool pairingStopped = false;
std::vector<std::string> sounds;
std::vector<uint32_t> powerOffEntries;
bool sensing = false;

namespace {
std::vector<std::string> lines;

void add(const char *fmt, va_list args)
{
    char text[logger::LINE_MAX];
    vsnprintf(text, sizeof(text), fmt, args);
    lines.push_back(text);
}

bool pressed()
{
    return nowMs < releaseAtMs;
}

void enterSystemOff()
{
    systemOff = true;
    systemOffAtMs = nowMs;
}
} // namespace

bool logged(const char *part)
{
    for (const std::string &line : lines)
        if (line.find(part) != std::string::npos)
            return true;
    return false;
}

void printLog()
{
    for (const std::string &line : lines)
        printf("[log] %s\n", line.c_str());
}

void reset()
{
    nowMs = 0;
    releaseAtMs = 0;
    usb = false;
    resetReason = 0;
    softDevice = true;
    radioSleeps = true;
    latchStuck = false;
    systemOff = false;
    systemOffAtMs = 0;
    gpregret = 0;
    resets = 0;
    ledOn = true;
    ledOffAtMs = 0;
    linkActive = true;
    linkStarts = 0;
    gpsOn = true;
    scanning = true;
    pairingStopped = false;
    sounds.clear();
    powerOffEntries.clear();
    sensing = false;
    lines.clear();
    fakePower = {};
    fakeP0.LATCH.value = 0;
    fakeP1.LATCH.value = 0;
}

} // namespace fake_power

using namespace fake_power;

NRF_GPIO_Type fakeP0, fakeP1;
NRF_POWER_Type fakePower;
const uint32_t g_ADigitalPinMap[] = {0, 1, 2, 3, 4, 5, 6, 7, 8};

Latch &Latch::operator=(uint32_t written)
{
    value &= ~written;
    const bool buttonSensed = this == &fakeP0.LATCH && sensing && (pressed() || latchStuck);
    if (buttonSensed)
        value |= 1u << BUTTON_PIN;
    return *this;
}

uint32_t millis()
{
    return nowMs;
}

void delay(uint32_t ms)
{
    nowMs += ms;
}

void NVIC_SystemReset()
{
    resets++;
}

uint32_t readResetReason()
{
    return resetReason;
}

int digitalRead(int pin)
{
    return pin == BUTTON_PIN && pressed() ? HIGH : 0;
}

void pinMode(int pin, int mode)
{
    if (pin != BUTTON_PIN)
        return;
    sensing = mode == INPUT_PULLDOWN_SENSE;
    fakeP0.PIN_CNF[pin] = (uint32_t)mode;
    if (sensing && (pressed() || latchStuck))
        fakeP0.LATCH.value |= 1u << BUTTON_PIN;
}

uint32_t sd_softdevice_is_enabled(uint8_t *p_softdevice_enabled)
{
    *p_softdevice_enabled = softDevice ? 1 : 0;
    return 0;
}

uint32_t sd_power_gpregret_clr(uint32_t, uint32_t mask)
{
    gpregret &= ~mask;
    return 0;
}

uint32_t sd_power_gpregret_set(uint32_t, uint32_t mask)
{
    gpregret |= mask;
    return 0;
}

uint32_t sd_power_system_off(void)
{
    enterSystemOff();
    return 0;
}

namespace logger {
void line(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    add(fmt, args);
    va_end(args);
}
void transient(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    add(fmt, args);
    va_end(args);
}
} // namespace logger

namespace battery {
bool usbPowered()
{
    return fake_power::usb;
}
} // namespace battery

namespace battery_log {
void addPowerOffEntry(uint32_t millivolts)
{
    fake_power::powerOffEntries.push_back(millivolts);
}
void save() {}
} // namespace battery_log

namespace bluetooth {
void scanOff(LogTo)
{
    fake_power::scanning = false;
}
} // namespace bluetooth

namespace board {
bool sleepRadio()
{
    return fake_power::radioSleeps;
}
void led(bool on)
{
    fake_power::ledOn = on;
    if (!on)
        fake_power::ledOffAtMs = fake_power::nowMs;
}
} // namespace board

namespace gps {
void off()
{
    fake_power::gpsOn = false;
}
} // namespace gps

namespace link_control {
bool active()
{
    return fake_power::linkActive;
}
void stop(bool)
{
    fake_power::linkActive = false;
}
void start()
{
    fake_power::linkActive = true;
    fake_power::linkStarts++;
}
} // namespace link_control

namespace pairing {
void stop(bool)
{
    fake_power::pairingStopped = true;
}
} // namespace pairing

namespace sound {
void poll() {}
void playToEnd() {}
void playShutdown()
{
    fake_power::sounds.push_back("shutdown");
}
void playRefuse(Kind kind)
{
    fake_power::sounds.push_back(kind == Kind::Event ? "refuse event" : "refuse hold");
}
} // namespace sound
