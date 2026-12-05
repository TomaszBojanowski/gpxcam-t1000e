// Read-only hardware diagnostics (reset reason, battery divider settling, the 64 MHz crystal)
// and the watchdog test.
// Nothing here changes flash or enters a sleep mode, except the test build's commands at the end.
// The one-off checks (button, P0.04, P0.05, VDDH) are documented in docs/HARDWARE.md.
#pragma once

#include <stdint.h>

namespace diag {

// Reset reason (RESETREAS), VBUS, regulator mode and the RESET pin setting.
void logResetInfo();

// Battery voltage after different waits since switching P1.06 on (0..50 ms, with
// P1.06 off for 0.5 s before each), then the normal reading. Blocks for about 4 s.
void battery();

// Test of the watchdog: holds the loop without feeding it, as a hang would (the USB and BLE
// tasks keep running). The watchdog restarts the card after watchdog::TIMEOUT_MS; this returns,
// with a log line, only if it did not, after twice that time.
void hang();

// The 64 MHz crystal (HFXO): in how much of 1 s it runs (1000 samples), as a log line kept in
// the history. With the radio idle ('link off') only a request holds it: USB's while the cable
// is in, none once it is out. After delayS seconds (up to CLOCK_CHECK_MAX_DELAY_S), so that it
// can be measured on the battery and read with 'log' afterwards. Blocks for 1 s when it runs.
constexpr uint32_t CLOCK_CHECK_MAX_DELAY_S = 600;
void checkClock(uint32_t delayS);

// Runs a crystal check that is due. Call from loop().
void poll();

#ifdef GPXCAM_TEST_COMMANDS
// Test builds only (platformio.ini, env t1000e_test): zeroes the start of both copies of
// littlefs's superblock, so that the file system does not mount, and restarts. The rest of the
// area keeps its data, so it is not the empty area of a new card (storage.h): the damage a flash
// write cut off by a hang can leave, for testing storage.h and pairing_copy.h on the card.
void breakFileSystem();

// Test builds only: 'diag storage break middle yes' erases one page of the file system that is not the
// first (the one with the most blocks in use) and restarts: it still mounts, but a directory or a file's
// block list is gone, as after a flash write cut off mid-page (storage.cpp).
void breakFileSystemPage();

// Test builds only: 'diag bat start' - once the cable is out, within BATTERY_START_WAIT_MS, reads the battery
// BATTERY_START_ROUNDS times in silence and right after the start melody begins, as setup() does at start, and
// logs the range of both (read with 'log' when the cable is back). Blocks for about 20 s.
constexpr uint32_t BATTERY_START_WAIT_MS = 60000;
constexpr uint8_t BATTERY_START_ROUNDS = 10;
void armBatteryStartTest();
#endif

} // namespace diag
