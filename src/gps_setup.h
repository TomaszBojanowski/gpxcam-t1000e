// GPS configuration after every power-on, in the GPS RAM only: check first, change
// only what differs. $PAIR513 (save to the GPS flash) is never sent.
#pragma once

namespace gps_setup {

// $PAIR001,<command>,<result>: the GPS's acknowledgement of a command (Quectel spec V1.4, 2.4.1).
constexpr long ACK_DONE = 0;
constexpr long ACK_IN_PROGRESS = 1; // a final result follows
constexpr long COMMAND_LOCK_SLEEP = 382; // $PAIR382

// True for an acknowledgement with a result the spec defines (0 done, 1 in progress, 2..5 failed).
bool readAck(const char *sentence, long *command, long *result);

// Starts the sequence; call right after the GPS is powered on.
void begin();

// Stops the sequence; call when the GPS is powered off.
void stop();

// Every received sentence with a valid checksum.
void handleSentence(const char *sentence);

// Timeouts and retries. Call from loop() while the GPS is on.
void poll();

const char *stateText();

} // namespace gps_setup
