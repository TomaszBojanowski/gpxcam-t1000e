// Fake of the Arduino core header for the storage tests (test/test_storage): the time, waits and the reset the
// stores and storage use. millis() and delay() run on a test clock (fake_flash.h).
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h> // as the real Arduino.h, which the card's sources rely on for snprintf
#include <string.h>

uint32_t millis();
void delay(uint32_t ms);
void NVIC_SystemReset(); // returns in the tests; fake_flash::resets counts it

// As in the Adafruit nRF52 core (cores/nRF5/Arduino.h): the smaller of two values of any types.
template <class T, class L> auto min(const T &a, const L &b) -> decltype((b < a) ? b : a)
{
    return (b < a) ? b : a;
}
