#include "button.h"

#include <Arduino.h>

namespace {

bool rawPressed = false;     // last raw reading
bool stablePressed = false;  // debounced state
bool longReported = false;   // LongPress already sent for the current hold
uint32_t rawChangedAt = 0;
uint32_t pressedAt = 0;
bool afterClick = false;      // the current press began soon after a short press
bool clickSeen = false;       // a short press has happened since start
bool lastWasDouble = false;   // it was the second one of a double click: the next press is not
uint32_t clickReleasedAt = 0;

} // namespace

namespace button {

bool pressed()
{
    return digitalRead(BUTTON_PIN) == HIGH; // active high
}

void begin()
{
    pinMode(BUTTON_PIN, INPUT_PULLDOWN);
    rawPressed = stablePressed = pressed();
    rawChangedAt = pressedAt = millis();
    longReported = stablePressed; // a hold that began before start is not a long press
}

Event poll()
{
    const uint32_t now = millis();
    const bool raw = pressed();
    if (raw != rawPressed) {
        rawPressed = raw;
        rawChangedAt = now;
    }

    if (rawPressed != stablePressed && now - rawChangedAt >= DEBOUNCE_MS) {
        stablePressed = rawPressed;
        if (stablePressed) {
            pressedAt = rawChangedAt; // the press began at its last raw change, after the bounces
            longReported = false;
            afterClick = clickSeen && pressedAt - clickReleasedAt <= CLICK_HOLD_GAP_MS;
        } else if (!longReported) {
            const uint32_t heldMs = rawChangedAt - pressedAt;
            const bool doubleClick = afterClick && !lastWasDouble && heldMs <= DOUBLE_CLICK_MAX_MS;
            clickSeen = true;
            lastWasDouble = doubleClick; // the next press is a click of its own (a hold of it pairs)
            clickReleasedAt = rawChangedAt;
            return {doubleClick ? Type::DoubleClick : Type::ShortPress, heldMs};
        }
    }

    if (stablePressed && !longReported && now - pressedAt >= LONG_PRESS_MS) {
        longReported = true;
        return {afterClick ? Type::ClickHold : Type::LongPress, now - pressedAt};
    }
    return {Type::None, 0};
}

} // namespace button
