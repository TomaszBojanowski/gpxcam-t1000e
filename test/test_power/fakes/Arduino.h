// Fake of the Arduino core and the nRF52840 registers that power.cpp uses, for its host tests (test/test_power).
// The button is pressed while the test's clock is before fake_power::releaseAtMs. GPIO LATCH (PS 6.9.1): writing 1
// clears a bit, but not the button's while it is pressed with SENSE on (INPUT_PULLDOWN_SENSE).
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

uint32_t millis();
void delay(uint32_t ms);
void NVIC_SystemReset();
uint32_t readResetReason(); // the core's wiring.h: RESETREAS saved at start

// The button (variants/t1000-e/variant.h: P0.06, active high with the internal pull-down).
#define BUTTON_PIN (0 + 6)
constexpr int HIGH = 1;
constexpr int INPUT_PULLDOWN = 3;
constexpr int INPUT_PULLDOWN_SENSE = 0x10; // the core's: pull-down with SENSE high
int digitalRead(int pin);
void pinMode(int pin, int mode);
extern const uint32_t g_ADigitalPinMap[];

struct Latch { // a LATCH register (PS 6.9.1)
    uint32_t value = 0;
    Latch &operator=(uint32_t written);
    operator uint32_t() const { return value; }
};
struct NRF_GPIO_Type {
    uint32_t DETECTMODE;
    Latch LATCH;
    uint32_t PIN_CNF[32];
};
extern NRF_GPIO_Type fakeP0, fakeP1;
#define NRF_P0 (&fakeP0)
#define NRF_P1 (&fakeP1)
constexpr uint32_t GPIO_DETECTMODE_DETECTMODE_Default = 0;

struct NRF_POWER_Type {
    uint32_t GPREGRET;
    uint32_t SYSTEMOFF; // written: System OFF, emulated (the test goes on)
};
extern NRF_POWER_Type fakePower;
#define NRF_POWER (&fakePower)
constexpr uint32_t POWER_SYSTEMOFF_SYSTEMOFF_Enter = 1;
constexpr uint32_t POWER_RESETREAS_OFF_Msk = 1u << 16; // woken from System OFF by DETECT (PS 5.3.7.1)
inline void __DSB() {}

// As in the Adafruit nRF52 core (cores/nRF5/Arduino.h): the smaller of two values of any types.
template <class T, class L> auto min(const T &a, const L &b) -> decltype((b < a) ? b : a)
{
    return (b < a) ? b : a;
}
