// Fake of the Arduino core header for the host tests of the state machines (test/test_sessions):
// only what newer_session, older_session, pairing, link_control and button use. millis() is the test clock
// (fake.h), the button's pin is fake::buttonPressed.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>  // as the real Arduino.h, which the card's sources rely on for snprintf
#include <stdlib.h>
#include <string.h>

uint32_t millis();

// The button (variants/t1000-e/variant.h: P0.06, active high with the internal pull-down).
constexpr int BUTTON_PIN = 6;
constexpr int HIGH = 1;
constexpr int INPUT_PULLDOWN = 3;
int digitalRead(int pin);
void pinMode(int pin, int mode);

// As in the Adafruit nRF52 core (cores/nRF5/Arduino.h): the smaller of two values of any types.
template <class T, class L> auto min(const T &a, const L &b) -> decltype((b < a) ? b : a)
{
    return (b < a) ? b : a;
}
