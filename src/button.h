// User button (P0.06): debounced short press, long press, double click and click + hold.
#pragma once

#include <stdint.h>

namespace button {

enum class Type { None, ShortPress, DoubleClick, LongPress, ClickHold };

struct Event {
    Type type;
    uint32_t heldMs; // how long the button was (or has been) held
};

// Debounce time: OneButton's default (_debounce_ms = 50), the library Meshtastic uses.
constexpr uint32_t DEBOUNCE_MS = 50;

// Long press threshold: hold 3 s to power off.
constexpr uint32_t LONG_PRESS_MS = 3000;

// Click + hold (pairing): a press that begins at most this long after a
// short press ended and is held for LONG_PRESS_MS.
constexpr uint32_t CLICK_HOLD_GAP_MS = 500;

// Double click (the shutter): such a press that ends within this, while a longer hold
// stays what it is (ClickHold, or a short press).
constexpr uint32_t DOUBLE_CLICK_MAX_MS = 1000;

// Configures the pin: active high, no resistor on the board, so the internal
// pull-down is used (as Meshtastic's INPUT_PULLDOWN_SENSE). See docs/HARDWARE.md.
void begin();

// The pin now, without debouncing.
bool pressed();

// Call from loop(). Returns at most one event per call: ShortPress on release
// before LONG_PRESS_MS, or DoubleClick instead when the press began within CLICK_HOLD_GAP_MS
// after a short press (not the second one of a double click) and lasted at most DOUBLE_CLICK_MAX_MS;
// once the hold reaches LONG_PRESS_MS, ClickHold if the press began within CLICK_HOLD_GAP_MS
// after a short press, otherwise LongPress (the release that follows is not reported).
Event poll();

} // namespace button
